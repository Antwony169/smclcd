/*
 * smclcd-dfu: the Supermicro USB LCD panel's on-chip USB bootloader from the
 * command line: read, erase, write and verify the firmware, read and set the
 * boot settings, and restart into the bootloader or the firmware.
 *
 * The panel's chip (Atmel AT89C5130A, 16 KB flash) has Atmel's USB DFU
 * bootloader (document 4287), USB ID 03eb:2ffd. A panel
 * running our development firmware restarts into it on a USB command ("boot");
 * any other panel gets there with the PSEN jumper fitted and a replug.
 *
 * This is the low-level helper of bin/smclcd-flash, which adds the safety
 * around it: a dry run by default, a factory backup before any erase, LCDproc
 * stopped, the boot settings put back, logs. Run on its own it does what it
 * is told at once.
 *
 * Build: cc -O2 -Wall -Wextra -o smclcd-dfu smclcd-dfu.c -lusb       (FreeBSD)
 *        cc -O2 -Wall -Wextra -o smclcd-dfu smclcd-dfu.c \
 *           $(pkg-config --cflags --libs libusb-1.0)                   (Linux)
 *
 * Usage: smclcd-dfu [--debug] [--log FILE] COMMAND [ARGS]
 *        smclcd-dfu --help | --version
 *   check IMAGE     check an image without the panel: prints used=N (bytes)
 *                   and release=X.YY if the image holds the panel's descriptor
 *   status          where the panel is: mode=app (with its release and serial),
 *                   mode=bootloader (with the bootloader's IDs and boot
 *                   settings) or mode=none; key=value lines on stdout
 *   wait boot|app S wait up to S seconds (1-600) for the bootloader or the panel
 *   boot            ask the panel's firmware to restart into the bootloader
 *                   (development builds only; other firmware ignores it)
 *   read FILE       save the 16 KB flash to FILE
 *   erase           erase the whole flash (this also resets BSB, SBV, SSB to FFh)
 *   write IMAGE     program IMAGE: Intel hex, or a raw binary from address 0 (a
 *                   32 KB dump is taken if everything above 16 KB is FFh)
 *   verify IMAGE    read the flash back and compare it with the bytes IMAGE
 *                   defines (gaps in a hex image are not compared)
 *   get NAME        print NAME=0xNN: BSB SBV SSB EB HSB BOOTVER ID1 ID2 MANUF
 *                   FAMILY PRODUCT REVISION
 *   set NAME VALUE  write BSB, SBV, SSB or EB (0-255), then read it back
 *   size            find the flash size on an ERASED chip: writes a test page
 *                   at 4000h, reads 0000h and 4000h back, erases again; prints
 *                   flash=16384 or flash=32768
 *   start           leave the bootloader and start the firmware
 * Messages go to stderr (--debug adds every USB request) and, with --log, to
 * FILE (appended, every level). Exit status: 0 done, 1 failed, 2 usage error.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (c) 2026 Tony Bowers <tony@bowerssystems.net>
 */

#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <libusb.h>

#define DFU_TOOL_VERSION	"1.3.0"

#define APP_VID			0x15d9	/* the panel running its firmware */
#define APP_PID			0x1133
#define APP_EP_OUT		0x02
#define BOOT_VID		0x03eb	/* Atmel's DFU bootloader */
#define BOOT_PID		0x2ffd
#define IFACE			0

#define FLASH_SIZE		0x4000	/* AT89C5130A: 16 KB */
#define DUMP_32K		0x8000	/* dfu-programmer reads this chip as the 32 KB AT89C5131 */
#define PAGE_SIZE		128
#define MAX_TRANSFER		0x400	/* bytes per program or read request */
#define CTRL_BLOCK		32	/* command block in front of a program request's data */
#define SUFFIX_LEN		16	/* DFU file suffix after the data */
#define USB_TIMEOUT_MS		5000
#define ERASE_TIMEOUT_MS	20000
#define BUSY_TRIES		400	/* status polls while the bootloader is busy */
#define START_WAIT_MS		3000	/* then the bootloader is reset if it is still there */
#define PACKET_LEN		16	/* the panel firmware's reports */
#define MAX_POLL_MS		1000	/* longest wait between status polls, whatever the bootloader says */
/* The panel's chip, AT89C5130A (read from a panel's bootloader; document 4287) */
#define CHIP_MANUF		0x58	/* Atmel */
#define CHIP_FAMILY		0xD7	/* C51 with USB */
#define CHIP_PRODUCT		0xF7

/* DFU class requests (document 4287, "Device Firmware Upgrade") */
#define DFU_DNLOAD		1
#define DFU_UPLOAD		2
#define DFU_GETSTATUS		3
#define DFU_CLRSTATUS		4
#define DFU_ABORT		6
#define REQ_OUT			0x21	/* class request to the interface, host to device */
#define REQ_IN			0xA1	/* the same, device to host */

#define STATE_DFU_IDLE		2
#define STATE_DNBUSY		4
#define STATE_ERROR		10
#define STATUS_OK		0x00

/* Command identifiers (first byte of a DFU_DNLOAD) */
#define CMD_PROG_START		0x01
#define CMD_DISPLAY		0x03
#define CMD_WRITE		0x04
#define CMD_READ_CONFIG		0x05

typedef struct {
	const char *name;
	unsigned char group;	/* data[0] of the read or write command */
	unsigned char index;	/* data[1] */
	int writable;
} Setting;

/* Boot settings and IDs (document 4287, "Reading/Programming Configuration Information") */
static const Setting settings[] = {
	{ "BSB", 0x01, 0x00, 1 },	/* boot status byte */
	{ "SBV", 0x01, 0x01, 1 },	/* software boot vector */
	{ "SSB", 0x01, 0x05, 1 },	/* software security byte */
	{ "EB", 0x01, 0x06, 1 },	/* extra byte */
	{ "HSB", 0x02, 0x00, 0 },	/* hardware byte (fuses): never written here */
	{ "BOOTVER", 0x00, 0x00, 0 },
	{ "ID1", 0x00, 0x01, 0 },
	{ "ID2", 0x00, 0x02, 0 },
	{ "MANUF", 0x01, 0x30, 0 },
	{ "FAMILY", 0x01, 0x31, 0 },
	{ "PRODUCT", 0x01, 0x60, 0 },
	{ "REVISION", 0x01, 0x61, 0 },
};
#define NUM_SETTINGS (sizeof(settings) / sizeof(settings[0]))

typedef struct {
	const char *name;
	int args;
	int (*run)(char **args);
} Command;

static libusb_context *ctx;
static libusb_device_handle *dev;
static int claimed;
static int debug;
static FILE *log_file;
/* Set by flash_size_probe() around its test write: a 16 KB chip's bootloader
 * may refuse an address above 3FFFh, which is then a finding, not an error. */
static int refusal_expected;

static int parse_options(int argc, char **argv);
static void usage(FILE *out);
static int run_command(int argc, char **argv);
static void msg(const char *level, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static int cmd_check(char **args);
static int image_release(const unsigned char *buf, int len);
static int cmd_status(char **args);
static int usb_init(void);
static int device_present(int vid, int pid);
static int device_count(int vid, int pid);
static int show_app(void);
static void printable(unsigned char *text);
static int usb_open(int vid, int pid, int claim);
static int usb_claim(void);
static int open_boot(void);
static int check_chip(void);
static int dfu_make_idle(void);
static int dfu_status(unsigned char *st, int timeout);
static const char *status_name(int status);
static int dfu_out(int request, const unsigned char *data, int len, int timeout);
static int show_settings(void);
static int config_read(const Setting *s, unsigned char *value);
static int dfu_wait(const char *what, int timeout);
static void sleep_ms(int ms);
static int dfu_in(int request, unsigned char *buf, int len);
static int cmd_wait(char **args);
static int cmd_boot(char **args);
static void boot_packet(unsigned char *pkt);
static int cmd_read(char **args);
static int flash_read(int base, unsigned char *buf, int len);
static int write_file(const char *path, const unsigned char *buf, int len);
static int cmd_erase(char **args);
static int cmd_write(char **args);
static int image_load(const char *path, unsigned char *buf, unsigned char *defined, int *end);
static int hex_load(FILE *f, const char *path, unsigned char *buf, unsigned char *defined, int *end);
static int hex_record(const char *line, unsigned char *buf, unsigned char *defined, int *end);
static int hex_decode(const char *text, unsigned char *rec, int max);
static int hex_digit(char c);
static int hex_data(const unsigned char *rec, unsigned char *buf, unsigned char *defined, int *end);
static int bin_load(FILE *f, const char *path, unsigned char *buf, unsigned char *defined, int *end);
static int all_erased(const unsigned char *buf, int len);
static int flash_program(int start, const unsigned char *data, int n);
static int cmd_verify(char **args);
static int cmd_get(char **args);
static const Setting *find_setting(const char *name);
static int cmd_set(char **args);
static int cmd_size(char **args);
static int flash_size_probe(void);
static int flash_is_erased(void);
static int size_write_test(const unsigned char *test);
static int size_verdict(const unsigned char *test, const unsigned char *low,
			const unsigned char *high);
static int config_write(const Setting *s, unsigned char value);
static int cmd_start(char **args);
static void kick_bootloader(void);
static int still_present(int vid, int pid, int ms);
static void usb_close_device(void);
static void usb_close(void);

static const Command commands[] = {
	{ "check", 1, cmd_check },
	{ "status", 0, cmd_status },
	{ "wait", 2, cmd_wait },
	{ "boot", 0, cmd_boot },
	{ "read", 1, cmd_read },
	{ "erase", 0, cmd_erase },
	{ "write", 1, cmd_write },
	{ "verify", 1, cmd_verify },
	{ "get", 1, cmd_get },
	{ "set", 2, cmd_set },
	{ "size", 0, cmd_size },
	{ "start", 0, cmd_start },
};


#ifndef SMCLCD_DFU_NO_MAIN
/**
 * main() - Run one command against the panel's bootloader or firmware.
 * @argc: Number of arguments.
 * @argv: The command line (see the top of the file).
 *
 * Side effects: USB access to the panel; may write files and the panel's flash.
 *
 * Return: 0 done, 1 failed, 2 usage error.
 */
int
main(int argc, char **argv)
{
	int first, rc;

	first = parse_options(argc, argv);
	if (first <= 0)
		return -first;
	rc = run_command(argc - first, argv + first);
	usb_close();
	if (log_file != NULL)
		fclose(log_file);
	return rc;
}
#endif


/**
 * parse_options() - Read the options in front of the command.
 * @argc: Number of arguments.
 * @argv: The arguments.
 *
 * Side effects: sets debug; opens the log file; prints the help or version.
 *
 * Return: the index of the command; 0 after --help or --version; -2 on a
 *         usage error (shown).
 */
static int
parse_options(int argc, char **argv)
{
	int i;

	for (i = 1; i < argc && strncmp(argv[i], "--", 2) == 0; i++) {
		if (strcmp(argv[i], "--debug") == 0)
			debug = 1;
		else if (strcmp(argv[i], "--help") == 0) {
			usage(stdout);
			return 0;
		}
		else if (strcmp(argv[i], "--version") == 0) {
			printf("smclcd-dfu %s\n", DFU_TOOL_VERSION);
			return 0;
		}
		else if (strcmp(argv[i], "--log") == 0 && i + 1 < argc) {
			log_file = fopen(argv[++i], "a");
			if (log_file == NULL)
				fprintf(stderr, "smclcd-dfu: cannot write the log %s: %s\n", argv[i],
					strerror(errno));
		}
		else {
			fprintf(stderr, "smclcd-dfu: unknown or incomplete option: %s (see --help)\n", argv[i]);
			return -2;
		}
	}
	return i;
}


/**
 * usage() - Print the usage.
 * @out: Where to.
 *
 * Side effects: writes @out.
 *
 * Return: nothing.
 */
static void
usage(FILE *out)
{
	fprintf(out,
		"usage: smclcd-dfu [--debug] [--log FILE] COMMAND [ARGS]\n"
		"  check IMAGE | status | wait boot|app SECONDS | boot | read FILE | erase | write IMAGE |\n"
		"  verify IMAGE | get NAME | set NAME VALUE | size | start\n"
		"The low-level helper of smclcd-flash, which adds the safety around it\n"
		"(dry run, factory backup, LCDproc stopped, boot settings restored).\n");
}


/**
 * run_command() - Find the command and run it.
 * @argc: Number of words from the command on.
 * @argv: The command and its arguments.
 *
 * Side effects: see the command.
 *
 * Return: 0 done, 1 failed, 2 usage error.
 */
static int
run_command(int argc, char **argv)
{
	size_t i;

	if (argc < 1) {
		fprintf(stderr, "smclcd-dfu: no command (see --help)\n");
		return 2;
	}
	for (i = 0; i < sizeof(commands) / sizeof(commands[0]); i++) {
		if (strcmp(argv[0], commands[i].name) != 0)
			continue;
		if (argc - 1 != commands[i].args) {
			fprintf(stderr, "smclcd-dfu: %s takes %d argument(s) (see --help)\n",
				argv[0], commands[i].args);
			return 2;
		}
		msg("DEBUG", "smclcd-dfu %s: %s", DFU_TOOL_VERSION, argv[0]);
		return commands[i].run(argv + 1) == 0 ? 0 : 1;
	}
	fprintf(stderr, "smclcd-dfu: unknown command: %s (see --help)\n", argv[0]);
	return 2;
}


/**
 * msg() - A message: stderr (DEBUG only with --debug) and the log (every level).
 * @level: ERROR, WARNING, INFO or DEBUG.
 * @fmt: printf format.
 * @...: Its arguments.
 *
 * Side effects: writes stderr and the log file.
 *
 * Return: nothing.
 */
static void
msg(const char *level, const char *fmt, ...)
{
	char line[600], stamp[32];
	time_t now = time(NULL);
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(line, sizeof(line), fmt, ap);
	va_end(ap);
	if (log_file != NULL) {
		strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S", localtime(&now));
		fprintf(log_file, "%s [%s] smclcd-dfu: %s\n", stamp, level, line);
		fflush(log_file);
	}
	if (strcmp(level, "DEBUG") == 0 && !debug)
		return;
	if (strcmp(level, "ERROR") == 0 || strcmp(level, "WARNING") == 0)
		fprintf(stderr, "smclcd-dfu: %s: %s\n", level, line);
	else
		fprintf(stderr, "smclcd-dfu: %s\n", line);
}


/**
 * cmd_check() - Check an image without the panel: Intel hex or raw binary
 * that fits the 16 KB flash. Prints used=N (bytes up to the last one used)
 * and, if the image holds the panel's USB descriptor, release=X.YY.
 * @args: The image.
 *
 * Side effects: reads the file.
 *
 * Return: 0 if it is usable, -1 if not (reported).
 */
static int
cmd_check(char **args)
{
	unsigned char buf[FLASH_SIZE], defined[FLASH_SIZE];
	int end;
	int release;

	if (image_load(args[0], buf, defined, &end) < 0)
		return -1;
	printf("used=%d\n", end);
	release = image_release(buf, end);
	if (release >= 0)
		printf("release=%x.%02x\n", release >> 8, release & 0xFF);
	return 0;
}

/**
 * image_release() - The device release (bcdDevice) in the panel's USB device
 * descriptor inside an image, so a backup taken in the bootloader (where the
 * firmware cannot be asked) still shows what it holds.
 * @buf: The image.
 * @len: Bytes of @buf to search.
 *
 * The descriptor is the 18 bytes 12h 01h ... with VID 15d9h, PID 1133h at
 * offsets 8 to 11 and bcdDevice (little endian) at 12 and 13.
 *
 * Side effects: none.
 *
 * Return: bcdDevice (e.g. 0x0100 for the factory firmware), or -1 if the
 * image has no such descriptor.
 */
static int
image_release(const unsigned char *buf, int len)
{
	int i;

	for (i = 0; i + 18 <= len; i++) {
		if (buf[i] != 0x12 || buf[i + 1] != 0x01)
			continue;
		if (buf[i + 8] != (APP_VID & 0xFF) || buf[i + 9] != (APP_VID >> 8))
			continue;
		if (buf[i + 10] != (APP_PID & 0xFF) || buf[i + 11] != (APP_PID >> 8))
			continue;
		return buf[i + 12] | (buf[i + 13] << 8);
	}
	return -1;
}


/**
 * cmd_status() - Where the panel is: firmware, bootloader or not connected.
 * @args: None.
 *
 * Side effects: USB access (the bootloader's settings are read).
 *
 * Return: 0, or -1 on a USB error.
 */
static int
cmd_status(char **args)
{
	(void)args;
	if (usb_init() < 0)
		return -1;
	if (device_present(BOOT_VID, BOOT_PID)) {
		printf("mode=bootloader\n");
		if (open_boot() < 0)
			return -1;
		return show_settings();
	}
	if (device_present(APP_VID, APP_PID)) {
		printf("mode=app\n");
		return show_app();
	}
	printf("mode=none\n");
	return 0;
}


/**
 * usb_init() - Start libusb (once).
 *
 * Side effects: sets ctx.
 *
 * Return: 0, or -1 (reported).
 */
static int
usb_init(void)
{
	int r;

	if (ctx != NULL)
		return 0;
	r = libusb_init(&ctx);
	if (r == 0)
		return 0;
	msg("ERROR", "cannot initialize libusb: %s", libusb_error_name(r));
	ctx = NULL;
	return -1;
}


/**
 * device_present() - Whether a USB device with this ID is connected.
 * @vid: Vendor ID.
 * @pid: Product ID.
 *
 * Side effects: lists the USB devices.
 *
 * Return: 1 if it is, 0 if not.
 */
static int
device_present(int vid, int pid)
{
	return device_count(vid, pid) > 0;
}


/**
 * device_count() - How many USB devices with this ID are connected.
 * @vid: Vendor ID.
 * @pid: Product ID.
 *
 * Side effects: lists the USB devices.
 *
 * Return: the number (0 if the list cannot be read).
 */
static int
device_count(int vid, int pid)
{
	libusb_device **list;
	struct libusb_device_descriptor d;
	ssize_t n, i;
	int found = 0;

	n = libusb_get_device_list(ctx, &list);
	for (i = 0; i < n; i++)
		if (libusb_get_device_descriptor(list[i], &d) == 0 && d.idVendor == vid
		    && d.idProduct == pid)
			found++;
	if (n >= 0)
		libusb_free_device_list(list, 1);
	return found;
}


/**
 * show_app() - The panel's firmware: its device release and serial (our
 * firmware's serial is its version, "-dev" for development builds).
 *
 * Side effects: opens the panel (without claiming it).
 *
 * Return: 0, or -1 if it cannot be opened (reported).
 */
static int
show_app(void)
{
	struct libusb_device_descriptor d;
	unsigned char serial[64] = "";

	if (usb_open(APP_VID, APP_PID, 0) != 0) {
		msg("ERROR", "the panel is connected but cannot be opened (run as root)");
		return -1;
	}
	if (libusb_get_device_descriptor(libusb_get_device(dev), &d) != 0)
		return -1;
	if (d.iSerialNumber != 0)
		libusb_get_string_descriptor_ascii(dev, d.iSerialNumber, serial, sizeof(serial));
	printable(serial);
	printf("release=%x.%02x\nserial=%s\n", d.bcdDevice >> 8, d.bcdDevice & 0xFF, (char *)serial);
	return 0;
}


/**
 * printable() - Replace every byte that is not printable ASCII with '?': a
 * device's strings must not add lines to the key=value output or put escape
 * sequences on a terminal.
 * @text: NUL-terminated text from the device.
 *
 * Side effects: rewrites @text; logs how many bytes were replaced.
 */
static void
printable(unsigned char *text)
{
	int i, replaced = 0;

	for (i = 0; text[i] != '\0'; i++) {
		if (text[i] < 0x20 || text[i] > 0x7E) {
			text[i] = '?';
			replaced++;
		}
	}
	if (replaced > 0)
		msg("DEBUG", "device string: %d unprintable byte(s) shown as '?'", replaced);
}


/**
 * usb_open() - Open a device by its ID, and claim interface 0 if asked.
 * @vid: Vendor ID.
 * @pid: Product ID.
 * @claim: 1 to claim the interface (detaching a kernel driver from it).
 *
 * Side effects: sets dev (and claimed).
 *
 * Return: 0, 1 if it is not connected (or cannot be opened), -1 on an error
 *         (reported).
 */
static int
usb_open(int vid, int pid, int claim)
{
	if (usb_init() < 0)
		return -1;
	dev = libusb_open_device_with_vid_pid(ctx, (uint16_t)vid, (uint16_t)pid);
	if (dev == NULL)
		return 1;
	msg("DEBUG", "opened %04x:%04x", vid, pid);
	return claim ? usb_claim() : 0;
}


/**
 * usb_claim() - Claim interface 0, detaching a kernel driver (the HID driver
 * holds the panel's firmware).
 *
 * Side effects: may detach a kernel driver; claims the interface; sets claimed.
 *
 * Return: 0, or -1 (reported).
 */
static int
usb_claim(void)
{
	int r;

	if (libusb_kernel_driver_active(dev, IFACE) == 1) {
		r = libusb_detach_kernel_driver(dev, IFACE);
		msg("DEBUG", "detach the kernel driver: %s", libusb_error_name(r));
	}
	r = libusb_claim_interface(dev, IFACE);
	if (r != 0) {
		msg("ERROR", "cannot claim the panel's USB interface: %s (is LCDd using it? "
		    "stop LCDproc first)", libusb_error_name(r));
		return -1;
	}
	claimed = 1;
	return 0;
}


/**
 * open_boot() - Open the bootloader and bring it to its idle state.
 *
 * Side effects: USB access; sets dev.
 *
 * Return: 0, or -1 (reported).
 */
static int
open_boot(void)
{
	int r;

	if (dev != NULL)
		return 0;
	if (usb_init() < 0)
		return -1;
	r = device_count(BOOT_VID, BOOT_PID);
	if (r > 1) {
		msg("ERROR", "%d USB DFU bootloaders (%04x:%04x) are connected: cannot tell which is the "
		    "panel; unplug the others. Nothing was changed", r, BOOT_VID, BOOT_PID);
		return -1;
	}
	r = usb_open(BOOT_VID, BOOT_PID, 1);
	if (r == 1)
		msg("ERROR", "the panel's bootloader (USB %04x:%04x) is not connected: fit the PSEN "
		    "jumper and replug the panel (a development build can use \"boot\")",
		    BOOT_VID, BOOT_PID);
	if (r != 0)
		return -1;
	if (dfu_make_idle() < 0)
		return -1;
	return check_chip();
}


/**
 * check_chip() - Make sure the bootloader belongs to the panel's chip
 * (AT89C5130A) before anything reads or changes it.
 *
 * Side effects: three configuration reads; closes the device if it is not the
 * panel's; logs.
 *
 * Return: 0 if it is, -1 if not or on a USB error (reported).
 */
static int
check_chip(void)
{
	static const struct { const char *name; unsigned char want; } ids[] = {
		{ "MANUF", CHIP_MANUF }, { "FAMILY", CHIP_FAMILY }, { "PRODUCT", CHIP_PRODUCT },
	};
	unsigned char value;
	size_t i;

	for (i = 0; i < sizeof(ids) / sizeof(ids[0]); i++) {
		if (config_read(find_setting(ids[i].name), &value) < 0)
			return -1;
		if (value != ids[i].want) {
			msg("ERROR", "the bootloader is not the panel's chip (AT89C5130A): %s=0x%02x, "
			    "expected 0x%02x. Nothing was changed", ids[i].name, value, ids[i].want);
			usb_close_device();
			return -1;
		}
	}
	msg("DEBUG", "bootloader chip: AT89C5130A (%02X %02X %02X)", CHIP_MANUF, CHIP_FAMILY,
	    CHIP_PRODUCT);
	return 0;
}


/**
 * dfu_make_idle() - Bring the bootloader to dfuIDLE with status OK: clear an
 * error, abort anything else (as dfu-programmer does).
 *
 * Side effects: USB requests.
 *
 * Return: 0, or -1 (reported).
 */
static int
dfu_make_idle(void)
{
	unsigned char st[6];
	int tries;

	for (tries = 0; tries < 4; tries++) {
		if (dfu_status(st, USB_TIMEOUT_MS) < 0)
			return -1;
		if (st[4] == STATE_DFU_IDLE && st[0] == STATUS_OK)
			return 0;
		if (st[4] == STATE_ERROR)
			dfu_out(DFU_CLRSTATUS, NULL, 0, USB_TIMEOUT_MS);
		else
			dfu_out(DFU_ABORT, NULL, 0, USB_TIMEOUT_MS);
	}
	msg("ERROR", "the bootloader does not become idle (state %d, status %s)", st[4],
	    status_name(st[0]));
	return -1;
}


/**
 * dfu_status() - DFU_GETSTATUS.
 * @st: The 6-byte reply: status, poll timeout (3 bytes), state, string index.
 * @timeout: USB timeout in ms.
 *
 * Side effects: one USB request.
 *
 * Return: 0, or -1 (reported).
 */
static int
dfu_status(unsigned char *st, int timeout)
{
	int r = libusb_control_transfer(dev, REQ_IN, DFU_GETSTATUS, 0, IFACE, st, 6,
					(unsigned int)timeout);

	if (r != 6) {
		msg("ERROR", "the bootloader did not answer the status request: %s",
		    r < 0 ? libusb_error_name(r) : "short reply");
		return -1;
	}
	msg("DEBUG", "status %s, state %d, poll %d ms", status_name(st[0]), st[4],
	    st[1] | (st[2] << 8) | (st[3] << 16));
	return 0;
}


/**
 * status_name() - A DFU status code's name (document 4287, table 7).
 * @status: The code.
 *
 * Side effects: none.
 *
 * Return: the name.
 */
static const char *
status_name(int status)
{
	static const char *names[] = { "OK", "errTARGET", "errFILE", "errWRITE", "errERASE",
		"errCHECK_ERASED", "errPROG", "errVERIFY", "errADDRESS", "errNOTDONE",
		"errFIRMWARE", "errVENDOR", "errUSBR", "errPOR", "errUNKNOWN", "errSTALLEDPKT" };

	if (status < 0 || status >= (int)(sizeof(names) / sizeof(names[0])))
		return "unknown status";
	return names[status];
}


/**
 * dfu_out() - A DFU request with data from the host (DNLOAD, CLRSTATUS, ABORT).
 * @request: The request.
 * @data: Its data, or NULL.
 * @len: Its length (0 for none).
 * @timeout: USB timeout in ms.
 *
 * Side effects: one USB request.
 *
 * Return: 0, or -1 (reported at debug level; the caller says what failed).
 */
static int
dfu_out(int request, const unsigned char *data, int len, int timeout)
{
	int r = libusb_control_transfer(dev, REQ_OUT, (uint8_t)request, 0, IFACE,
					(unsigned char *)data, (uint16_t)len, (unsigned int)timeout);

	msg("DEBUG", "request %d, %d bytes%s%02x %02x %02x: %s", request, len,
	    len > 0 ? ", starting " : " ", len > 0 ? data[0] : 0, len > 1 ? data[1] : 0,
	    len > 2 ? data[2] : 0, r < 0 ? libusb_error_name(r) : "done");
	return (r == len) ? 0 : -1;
}


/**
 * show_settings() - Print the bootloader's IDs and boot settings, one
 * NAME=0xNN line each.
 *
 * Side effects: USB requests.
 *
 * Return: 0, or -1 (reported).
 */
static int
show_settings(void)
{
	unsigned char v;
	size_t i;

	for (i = 0; i < NUM_SETTINGS; i++) {
		if (config_read(&settings[i], &v) < 0)
			return -1;
		printf("%s=0x%02x\n", settings[i].name, v);
	}
	return 0;
}


/**
 * config_read() - Read one boot setting or ID.
 * @s: Which.
 * @value: Where to store it.
 *
 * Side effects: USB requests.
 *
 * Return: 0, or -1 (reported).
 */
static int
config_read(const Setting *s, unsigned char *value)
{
	unsigned char cmd[3] = { CMD_READ_CONFIG, s->group, s->index };

	if (dfu_out(DFU_DNLOAD, cmd, sizeof(cmd), USB_TIMEOUT_MS) < 0
	    || dfu_wait(s->name, USB_TIMEOUT_MS) < 0) {
		msg("ERROR", "reading %s failed", s->name);
		return -1;
	}
	if (dfu_in(DFU_UPLOAD, value, 1) != 1) {
		msg("ERROR", "the bootloader did not send %s", s->name);
		return -1;
	}
	return 0;
}


/**
 * dfu_wait() - Wait until the bootloader has done the last request: poll its
 * status while it is busy; on an error status, clear it.
 * @what: What was asked, for the error message.
 * @timeout: USB timeout of each status request, in ms.
 *
 * Side effects: USB requests; sleeps.
 *
 * Return: 0, or -1 (reported).
 */
static int
dfu_wait(const char *what, int timeout)
{
	unsigned char st[6];
	int tries, poll;

	for (tries = 0; tries < BUSY_TRIES; tries++) {
		if (dfu_status(st, timeout) < 0)
			return -1;
		if (st[0] != STATUS_OK) {
			msg(refusal_expected ? "INFO" : "ERROR", "%s: the bootloader reports %s", what,
			    status_name(st[0]));
			dfu_out(DFU_CLRSTATUS, NULL, 0, USB_TIMEOUT_MS);
			return -1;
		}
		if (st[4] != STATE_DNBUSY)
			return 0;
		poll = st[1] | (st[2] << 8) | (st[3] << 16);
		if (poll > MAX_POLL_MS) {
			msg("DEBUG", "%s: the bootloader asks for %d ms between polls; waiting %d ms",
			    what, poll, MAX_POLL_MS);
			poll = MAX_POLL_MS;
		}
		sleep_ms(poll > 0 ? poll : 10);
	}
	msg("ERROR", "%s: the bootloader stayed busy", what);
	return -1;
}


/**
 * sleep_ms() - Sleep.
 * @ms: Milliseconds.
 *
 * Side effects: none.
 *
 * Return: nothing.
 */
static void
sleep_ms(int ms)
{
	struct timespec ts;

	ts.tv_sec = ms / 1000;
	ts.tv_nsec = (long)(ms % 1000) * 1000000L;
	nanosleep(&ts, NULL);
}


/**
 * dfu_in() - A DFU request with data from the device (UPLOAD).
 * @request: The request.
 * @buf: Where the data goes.
 * @len: How many bytes are expected.
 *
 * Side effects: one USB request.
 *
 * Return: the number of bytes received, or a negative libusb error.
 */
static int
dfu_in(int request, unsigned char *buf, int len)
{
	int r = libusb_control_transfer(dev, REQ_IN, (uint8_t)request, 0, IFACE, buf,
					(uint16_t)len, USB_TIMEOUT_MS);

	msg("DEBUG", "request %d, %d bytes expected: %s%d", request, len,
	    r < 0 ? libusb_error_name(r) : "got ", r < 0 ? 0 : r);
	return r;
}


/**
 * cmd_wait() - Wait for the bootloader or the panel's firmware to appear.
 * @args: "boot" or "app", and the seconds (1-600).
 *
 * Side effects: lists the USB devices every half second.
 *
 * Return: 0 when it is there, -1 if not in time or on a bad argument (reported).
 */
static int
cmd_wait(char **args)
{
	int boot = strcmp(args[0], "boot") == 0;
	char *rest;
	long secs = strtol(args[1], &rest, 10);
	int i;

	if ((!boot && strcmp(args[0], "app") != 0) || rest == args[1] || *rest != '\0'
	    || secs < 1 || secs > 600) {
		msg("ERROR", "wait boot|app SECONDS (1-600), not \"%s %s\"", args[0], args[1]);
		return -1;
	}
	if (usb_init() < 0)
		return -1;
	for (i = 0; i < (int)secs * 2; i++) {
		if (device_present(boot ? BOOT_VID : APP_VID, boot ? BOOT_PID : APP_PID)) {
			msg("DEBUG", "%s found after %d ms", args[0], i * 500);
			return 0;
		}
		sleep_ms(500);
	}
	msg("ERROR", "no %s within %ld s", boot ? "bootloader (USB 03eb:2ffd)" : "panel (USB 15d9:1133)",
	    secs);
	return -1;
}


/**
 * cmd_boot() - Ask the panel's firmware to restart into the bootloader:
 * command F0 'B' 'O' 'O' 'T', which only our development builds have.
 * @args: None.
 *
 * Side effects: claims the panel (detaching the HID driver); one USB write;
 *               the panel then leaves the bus and comes back as the bootloader.
 *
 * Return: 0 if the command was sent, -1 if not (reported).
 */
static int
cmd_boot(char **args)
{
	unsigned char pkt[PACKET_LEN];
	int r, n = 0;

	(void)args;
	r = usb_open(APP_VID, APP_PID, 1);
	if (r == 1)
		msg("ERROR", "the panel (USB %04x:%04x) is not connected", APP_VID, APP_PID);
	if (r != 0)
		return -1;
	boot_packet(pkt);
	r = libusb_interrupt_transfer(dev, APP_EP_OUT, pkt, PACKET_LEN, &n, USB_TIMEOUT_MS);
	if (r != 0 || n != PACKET_LEN) {
		msg("ERROR", "sending the bootloader command failed: %s", libusb_error_name(r));
		return -1;
	}
	msg("INFO", "asked the firmware to restart into its bootloader (development builds "
	    "only; other firmware ignores it)");
	return 0;
}


/**
 * boot_packet() - The firmware's bootloader command: bb f0 'B' 'O' 'O' 'T',
 * zero padded, with the checksum that makes all 16 bytes sum to 0.
 * @pkt: 16 bytes.
 *
 * Side effects: fills @pkt.
 *
 * Return: nothing.
 */
static void
boot_packet(unsigned char *pkt)
{
	static const unsigned char head[] = { 0xBB, 0xF0, 'B', 'O', 'O', 'T' };
	unsigned int sum = 0;
	int i;

	memset(pkt, 0, PACKET_LEN);
	memcpy(pkt, head, sizeof(head));
	for (i = 0; i < PACKET_LEN - 1; i++)
		sum += pkt[i];
	pkt[PACKET_LEN - 1] = (unsigned char)(0x100 - (sum & 0xFF));
}


/**
 * cmd_read() - Save the whole flash to a file.
 * @args: The file.
 *
 * Side effects: USB requests; writes the file.
 *
 * Return: 0, or -1 (reported).
 */
static int
cmd_read(char **args)
{
	unsigned char buf[FLASH_SIZE];

	if (open_boot() < 0 || flash_read(0, buf, FLASH_SIZE) < 0)
		return -1;
	if (write_file(args[0], buf, FLASH_SIZE) < 0)
		return -1;
	msg("INFO", "read %d bytes of flash into %s", FLASH_SIZE, args[0]);
	return 0;
}


/**
 * flash_read() - Read the flash from @base, MAX_TRANSFER bytes per request:
 * a display command (03 00 start end), then an upload.
 * @base: First address.
 * @buf: Where the data goes.
 * @len: How many bytes (@base + @len at most 32 KB).
 *
 * Side effects: USB requests.
 *
 * Return: 0, or -1 (reported).
 */
static int
flash_read(int base, unsigned char *buf, int len)
{
	unsigned char cmd[6] = { CMD_DISPLAY, 0x00 };
	int off, start, n, end;

	for (off = 0; off < len; off += n) {
		n = (len - off < MAX_TRANSFER) ? len - off : MAX_TRANSFER;
		start = base + off;
		end = start + n - 1;
		cmd[2] = (unsigned char)(start >> 8);
		cmd[3] = (unsigned char)start;
		cmd[4] = (unsigned char)(end >> 8);
		cmd[5] = (unsigned char)end;
		if (dfu_out(DFU_DNLOAD, cmd, sizeof(cmd), USB_TIMEOUT_MS) < 0
		    || dfu_in(DFU_UPLOAD, buf + off, n) != n) {
			msg("ERROR", "reading the flash at %04x-%04x failed", start, end);
			dfu_make_idle();
			return -1;
		}
	}
	return 0;
}


/**
 * write_file() - Write a buffer to a file.
 * @path: The file.
 * @buf: The data.
 * @len: Its length.
 *
 * Side effects: creates or replaces the file.
 *
 * Return: 0, or -1 (reported).
 */
static int
write_file(const char *path, const unsigned char *buf, int len)
{
	FILE *f = fopen(path, "wb");

	if (f == NULL) {
		msg("ERROR", "cannot write %s: %s", path, strerror(errno));
		return -1;
	}
	if (fwrite(buf, 1, (size_t)len, f) != (size_t)len || fclose(f) != 0) {
		msg("ERROR", "writing %s failed: %s", path, strerror(errno));
		return -1;
	}
	return 0;
}


/**
 * cmd_erase() - Erase the whole flash (04 00 FF). The bootloader also resets
 * BSB, SBV and SSB to FFh; the caller puts back what it needs.
 * @args: None.
 *
 * Side effects: erases the panel's flash.
 *
 * Return: 0, or -1 (reported).
 */
static int
cmd_erase(char **args)
{
	static const unsigned char cmd[3] = { CMD_WRITE, 0x00, 0xFF };

	(void)args;
	if (open_boot() < 0)
		return -1;
	if (dfu_out(DFU_DNLOAD, cmd, sizeof(cmd), USB_TIMEOUT_MS) < 0
	    || dfu_wait("erase", ERASE_TIMEOUT_MS) < 0) {
		msg("ERROR", "erasing the flash failed");
		return -1;
	}
	msg("INFO", "flash erased");
	return 0;
}


/**
 * cmd_write() - Program an image: from address 0 to its end rounded up to a
 * page, MAX_TRANSFER bytes per request (gaps in a hex image are FFh, as erased).
 * @args: The image (Intel hex, or raw binary from address 0).
 *
 * Side effects: reads the image; writes the panel's flash.
 *
 * Return: 0, or -1 (reported).
 */
static int
cmd_write(char **args)
{
	unsigned char buf[FLASH_SIZE], defined[FLASH_SIZE];
	int end, top, start, n;

	if (image_load(args[0], buf, defined, &end) < 0 || open_boot() < 0)
		return -1;
	top = (end + PAGE_SIZE - 1) / PAGE_SIZE * PAGE_SIZE;
	for (start = 0; start < top; start += n) {
		n = (top - start < MAX_TRANSFER) ? top - start : MAX_TRANSFER;
		if (flash_program(start, buf + start, n) < 0) {
			msg("ERROR", "programming the flash at %04x failed", start);
			return -1;
		}
	}
	msg("INFO", "wrote %d bytes from %s (%d used)", top, args[0], end);
	return 0;
}


/**
 * image_load() - Load an image: Intel hex if it starts with ':', else a raw
 * binary from address 0.
 * @path: The image.
 * @buf: FLASH_SIZE bytes; FFh where the image has no data.
 * @defined: FLASH_SIZE flags: 1 where the image has data.
 * @end: One past its last byte.
 *
 * Side effects: reads the file.
 *
 * Return: 0, or -1 (reported).
 */
static int
image_load(const char *path, unsigned char *buf, unsigned char *defined, int *end)
{
	FILE *f = fopen(path, "rb");
	int c, rc;

	if (f == NULL) {
		msg("ERROR", "cannot read %s: %s", path, strerror(errno));
		return -1;
	}
	memset(buf, 0xFF, FLASH_SIZE);
	memset(defined, 0, FLASH_SIZE);
	*end = 0;
	c = fgetc(f);
	ungetc(c, f);
	if (c == ':')
		rc = hex_load(f, path, buf, defined, end);
	else
		rc = bin_load(f, path, buf, defined, end);
	fclose(f);
	if (rc == 0 && *end == 0) {
		msg("ERROR", "%s has no data", path);
		rc = -1;
	}
	return rc;
}


/**
 * hex_load() - Read an Intel hex image line by line, up to its end record.
 * @f: The open file.
 * @path: Its name, for messages.
 * @buf: Where the data goes.
 * @defined: Flags of the bytes it sets.
 * @end: One past the last byte (raised by each data record).
 *
 * Side effects: reads @f.
 *
 * Return: 0, or -1 (reported with the line number).
 */
static int
hex_load(FILE *f, const char *path, unsigned char *buf, unsigned char *defined, int *end)
{
	char line[600];
	int lineno = 0, r;

	while (fgets(line, sizeof(line), f) != NULL) {
		lineno++;
		r = hex_record(line, buf, defined, end);
		if (r == 1)
			return 0;
		if (r < 0) {
			msg("ERROR", "%s line %d: not a valid Intel hex record for this 16 KB panel",
			    path, lineno);
			return -1;
		}
	}
	msg("ERROR", "%s: no end-of-file record (cut short?)", path);
	return -1;
}


/**
 * hex_record() - One Intel hex record: data (00) is stored, end (01) ends the
 * file, an extended address (02, 04) must be 0, start addresses (03, 05) are
 * ignored. Line ends and the checksum are checked.
 * @line: The record, with its line end.
 * @buf: Where data goes.
 * @defined: Flags of the bytes it sets.
 * @end: One past the last byte (raised by data).
 *
 * Side effects: writes @buf, @defined and @end.
 *
 * Return: 0 for a record taken, 1 for the end record, -1 if invalid.
 */
static int
hex_record(const char *line, unsigned char *buf, unsigned char *defined, int *end)
{
	unsigned char rec[262];
	int n = hex_decode(line, rec, sizeof(rec));

	if (n < 5 || n != rec[0] + 5)
		return -1;
	switch (rec[3]) {
	case 0x00:
		return hex_data(rec, buf, defined, end);
	case 0x01:
		return 1;
	case 0x02:
	case 0x04:
		return (rec[0] == 2 && rec[4] == 0 && rec[5] == 0) ? 0 : -1;
	case 0x03:
	case 0x05:
		return 0;
	}
	return -1;
}


/**
 * hex_decode() - Decode ":" and hex digit pairs, check the checksum (all
 * bytes sum to 0).
 * @text: The record, from ':' to the line end (CR, LF or NUL).
 * @rec: Where the bytes go.
 * @max: Size of @rec.
 *
 * Side effects: writes @rec.
 *
 * Return: the number of bytes, or -1 if not ':' + hex pairs or a bad checksum.
 */
static int
hex_decode(const char *text, unsigned char *rec, int max)
{
	unsigned int sum = 0;
	int n = 0, hi, lo;

	if (*text++ != ':')
		return -1;
	while (*text != '\0' && *text != '\r' && *text != '\n') {
		hi = hex_digit(text[0]);
		lo = (hi < 0) ? -1 : hex_digit(text[1]);
		if (n == max || lo < 0)
			return -1;
		rec[n] = (unsigned char)(hi * 16 + lo);
		sum += rec[n++];
		text += 2;
	}
	return ((sum & 0xFF) == 0) ? n : -1;
}


/**
 * hex_digit() - The value of one hex digit.
 * @c: The character.
 *
 * Side effects: none.
 *
 * Return: 0-15, or -1 if @c is not a hex digit.
 */
static int
hex_digit(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}


/**
 * hex_data() - Store a data record, which must fit the 16 KB flash.
 * @rec: The decoded record: count, address (2 bytes), type, data, checksum.
 * @buf: The image.
 * @defined: Flags of the bytes it sets.
 * @end: One past the last byte so far.
 *
 * Side effects: writes @buf, @defined and @end.
 *
 * Return: 0, or -1 if it does not fit.
 */
static int
hex_data(const unsigned char *rec, unsigned char *buf, unsigned char *defined, int *end)
{
	int count = rec[0], addr = (rec[1] << 8) | rec[2];

	if (addr + count > FLASH_SIZE)
		return -1;
	memcpy(buf + addr, rec + 4, (size_t)count);
	memset(defined + addr, 1, (size_t)count);
	if (addr + count > *end)
		*end = addr + count;
	return 0;
}


/**
 * bin_load() - Read a raw binary image from address 0. A 32 KB dump (as
 * dfu-programmer reads this chip) is taken when everything above 16 KB is
 * FFh: that half does not exist on the AT89C5130A.
 * @f: The open file.
 * @path: Its name, for messages.
 * @buf: Where the data goes.
 * @defined: Flags of the bytes it sets (all it read, up to 16 KB).
 * @end: Its length (at most 16 KB).
 *
 * Side effects: reads @f.
 *
 * Return: 0, or -1 if it does not fit the flash (reported).
 */
static int
bin_load(FILE *f, const char *path, unsigned char *buf, unsigned char *defined, int *end)
{
	static unsigned char upper[DUMP_32K - FLASH_SIZE];
	size_t n = fread(buf, 1, FLASH_SIZE, f), extra;

	extra = fread(upper, 1, sizeof(upper), f);
	if (fgetc(f) != EOF || (extra > 0 && !all_erased(upper, (int)extra))) {
		msg("ERROR", "%s is larger than the panel's %d KB flash", path, FLASH_SIZE / 1024);
		return -1;
	}
	if (extra > 0)
		msg("DEBUG", "%s: %zu bytes above 16 KB, all FFh: ignored", path, extra);
	memset(defined, 1, n);
	*end = (int)n;
	return 0;
}


/**
 * all_erased() - Whether every byte is FFh.
 * @buf: The bytes.
 * @len: How many.
 *
 * Side effects: none.
 *
 * Return: 1 or 0.
 */
static int
all_erased(const unsigned char *buf, int len)
{
	int i;

	for (i = 0; i < len; i++)
		if (buf[i] != 0xFF)
			return 0;
	return 1;
}


/**
 * flash_program() - Program one block: a 32-byte command block (01 00 start
 * end), the data, and the 16-byte DFU suffix, in one download (document 4287,
 * "Programming the Flash"); start is a multiple of 32, so no alignment bytes.
 * @start: First address.
 * @data: The bytes.
 * @n: How many (at most MAX_TRANSFER).
 *
 * Side effects: writes the panel's flash.
 *
 * Return: 0, or -1 (reported).
 */
static int
flash_program(int start, const unsigned char *data, int n)
{
	static const unsigned char suffix[SUFFIX_LEN] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
		0x00, 0x01, 'U', 'F', 'D', SUFFIX_LEN };
	unsigned char req[CTRL_BLOCK + MAX_TRANSFER + SUFFIX_LEN];
	int end = start + n - 1;

	memset(req, 0, CTRL_BLOCK);
	req[0] = CMD_PROG_START;
	req[1] = 0x00;		/* flash, not EEPROM */
	req[2] = (unsigned char)(start >> 8);
	req[3] = (unsigned char)start;
	req[4] = (unsigned char)(end >> 8);
	req[5] = (unsigned char)end;
	memcpy(req + CTRL_BLOCK, data, (size_t)n);
	memcpy(req + CTRL_BLOCK + n, suffix, SUFFIX_LEN);
	if (dfu_out(DFU_DNLOAD, req, CTRL_BLOCK + n + SUFFIX_LEN, USB_TIMEOUT_MS) < 0)
		return -1;
	return dfu_wait("program", USB_TIMEOUT_MS);
}


/**
 * cmd_verify() - Read the flash back and compare it with the bytes an image
 * defines (a hex image's gaps hold whatever the writer put there).
 * @args: The image.
 *
 * Side effects: reads the image; USB requests.
 *
 * Return: 0 if they match, -1 if not or on an error (reported).
 */
static int
cmd_verify(char **args)
{
	unsigned char want[FLASH_SIZE], have[FLASH_SIZE], defined[FLASH_SIZE];
	int end, i, compared = 0;

	if (image_load(args[0], want, defined, &end) < 0 || open_boot() < 0
	    || flash_read(0, have, FLASH_SIZE) < 0)
		return -1;
	for (i = 0; i < end; i++) {
		if (!defined[i])
			continue;
		compared++;
		if (want[i] == have[i])
			continue;
		msg("ERROR", "the flash differs from %s at %04x (%02x, expected %02x)", args[0], i,
		    have[i], want[i]);
		return -1;
	}
	msg("INFO", "verified: the flash matches the %d bytes %s defines", compared, args[0]);
	return 0;
}


/**
 * cmd_get() - Print one boot setting or ID.
 * @args: Its name.
 *
 * Side effects: USB requests.
 *
 * Return: 0, or -1 (reported).
 */
static int
cmd_get(char **args)
{
	const Setting *s = find_setting(args[0]);
	unsigned char v;

	if (s == NULL || open_boot() < 0 || config_read(s, &v) < 0)
		return -1;
	printf("%s=0x%02x\n", s->name, v);
	return 0;
}


/**
 * find_setting() - Look up a boot setting or ID by name.
 * @name: The name (as listed by status).
 *
 * Side effects: none.
 *
 * Return: the setting, or NULL (reported).
 */
static const Setting *
find_setting(const char *name)
{
	size_t i;

	for (i = 0; i < NUM_SETTINGS; i++)
		if (strcmp(name, settings[i].name) == 0)
			return &settings[i];
	msg("ERROR", "unknown setting \"%s\"", name);
	return NULL;
}


/**
 * cmd_set() - Write a boot setting (BSB, SBV, SSB or EB) and read it back.
 * @args: The name and the value (0-255, decimal or 0x hex).
 *
 * Side effects: writes the panel's boot settings.
 *
 * Return: 0, or -1 (reported).
 */
static int
cmd_set(char **args)
{
	const Setting *s = find_setting(args[0]);
	char *rest;
	long v = strtol(args[1], &rest, 0);
	unsigned char back;

	if (s == NULL)
		return -1;
	if (!s->writable || *rest != '\0' || v < 0 || v > 255) {
		msg("ERROR", "set: %s cannot be set to \"%s\" (BSB, SBV, SSB or EB, 0-255)", s->name,
		    args[1]);
		return -1;
	}
	if (open_boot() < 0 || config_write(s, (unsigned char)v) < 0 || config_read(s, &back) < 0)
		return -1;
	if (back != v) {
		msg("ERROR", "%s reads back as 0x%02x after writing 0x%02lx", s->name, back, v);
		return -1;
	}
	msg("INFO", "%s set to 0x%02lx", s->name, v);
	return 0;
}


/**
 * config_write() - Write one boot setting (04 01 index value).
 * @s: Which.
 * @value: The value.
 *
 * Side effects: writes the panel's boot settings.
 *
 * Return: 0, or -1 (reported).
 */
static int
config_write(const Setting *s, unsigned char value)
{
	unsigned char cmd[4] = { CMD_WRITE, s->group, s->index, value };

	if (dfu_out(DFU_DNLOAD, cmd, sizeof(cmd), USB_TIMEOUT_MS) < 0
	    || dfu_wait(s->name, USB_TIMEOUT_MS) < 0) {
		msg("ERROR", "writing %s failed", s->name);
		return -1;
	}
	return 0;
}


/**
 * cmd_size() - Find the flash size (AT89C5130A: 16 KB, AT89C5131A: 32 KB; the
 * bootloader reports the same IDs for both) and print flash=N.
 * @args: None.
 *
 * Side effects: writes one test page into an erased flash and erases it again.
 *
 * Return: 0, or -1 (reported).
 */
static int
cmd_size(char **args)
{
	int size;

	(void)args;
	size = flash_size_probe();
	if (size < 0)
		return -1;
	printf("flash=%d\n", size);
	return 0;
}

/**
 * flash_size_probe() - Write a test page at 4000h of an erased chip and see
 * where it lands: kept at 4000h with 0000h still blank means 32 KB; showing
 * up at 0000h (the address wraps), refused, or not kept (reads there return
 * whatever is on the bus) means 16 KB.
 *
 * Side effects: USB requests; programs one page; erases the whole flash
 * (BSB, SBV and SSB go to FFh) whenever it wrote.
 *
 * Return: 0x4000 or 0x8000; -1 if the flash is not erased (nothing written) or
 * a step failed (reported).
 */
static int
flash_size_probe(void)
{
	unsigned char test[PAGE_SIZE];
	int i, size;

	if (open_boot() < 0 || !flash_is_erased())
		return -1;
	for (i = 0; i < PAGE_SIZE; i++)
		test[i] = (unsigned char)(i ^ 0x5A);
	size = size_write_test(test);
	if (cmd_erase(NULL) < 0)
		return -1;
	msg("DEBUG", "flash size probe: %d", size);
	return size;
}

/**
 * flash_is_erased() - Whether the first 16 KB of the flash are all FFh.
 *
 * Side effects: USB requests (reads).
 *
 * Return: 1 if erased; 0 if not or unreadable (reported).
 */
static int
flash_is_erased(void)
{
	unsigned char buf[FLASH_SIZE];

	if (flash_read(0, buf, FLASH_SIZE) < 0)
		return 0;
	if (all_erased(buf, FLASH_SIZE))
		return 1;
	msg("ERROR", "size needs an erased flash (smclcd-dfu erase first): the test page "
	    "would overwrite the firmware; nothing was written");
	return 0;
}

/**
 * size_write_test() - Program @test at 4000h, read 0000h and 4000h back.
 * @test: The test page (PAGE_SIZE bytes).
 *
 * Side effects: USB requests; programs one page.
 *
 * Return: 0x4000 or 0x8000, or -1 (reported).
 */
static int
size_write_test(const unsigned char *test)
{
	unsigned char low[PAGE_SIZE], high[PAGE_SIZE];
	int r;

	refusal_expected = 1;
	r = flash_program(FLASH_SIZE, test, PAGE_SIZE);
	refusal_expected = 0;
	if (r < 0) {
		msg("INFO", "the bootloader refused the test page at %04x: 16 KB flash", FLASH_SIZE);
		return dfu_make_idle() < 0 ? -1 : 0x4000;
	}
	if (flash_read(0, low, PAGE_SIZE) < 0 || flash_read(FLASH_SIZE, high, PAGE_SIZE) < 0)
		return -1;
	return size_verdict(test, low, high);
}

/**
 * size_verdict() - Where the test page landed, and what that means.
 * @test: The test page written at 4000h.
 * @low: What 0000h holds now.
 * @high: What 4000h holds now.
 *
 * Side effects: none (messages).
 *
 * Return: 0x4000 or 0x8000, or -1 if the result makes no sense (reported).
 */
static int
size_verdict(const unsigned char *test, const unsigned char *low, const unsigned char *high)
{
	if (memcmp(low, test, PAGE_SIZE) == 0) {
		msg("INFO", "the page written at %04x appeared at 0000: addresses wrap, 16 KB flash",
		    FLASH_SIZE);
		return 0x4000;
	}
	if (memcmp(high, test, PAGE_SIZE) == 0 && all_erased(low, PAGE_SIZE)) {
		msg("INFO", "the page stayed at %04x and 0000 stayed erased: 32 KB flash", FLASH_SIZE);
		return 0x8000;
	}
	if (all_erased(low, PAGE_SIZE)) {
		/* Seen on the bench panel: after a full erase 4000h-7FFFh reads changing,
		 * non-FFh bytes and keeps nothing: no memory there. */
		msg("INFO", "the page written at %04x was not kept (it reads %02x %02x %02x ..): "
		    "16 KB flash", FLASH_SIZE, high[0], high[1], high[2]);
		return 0x4000;
	}
	msg("ERROR", "unexpected result of the size test (0000: %02x.., %04x: %02x..)", low[0],
	    FLASH_SIZE, high[0]);
	return -1;
}


/**
 * cmd_start() - Start the firmware with a hardware reset (04 03 00, then an
 * empty download), and make sure it happens (see kick_bootloader()).
 * @args: None.
 *
 * Side effects: the panel leaves the bootloader and comes back as itself; may
 *               reset the bootloader's USB device.
 *
 * Return: 0, or -1 (reported).
 */
static int
cmd_start(char **args)
{
	static const unsigned char cmd[3] = { CMD_WRITE, 0x03, 0x00 };

	(void)args;
	if (open_boot() < 0)
		return -1;
	if (dfu_out(DFU_DNLOAD, cmd, sizeof(cmd), USB_TIMEOUT_MS) < 0) {
		msg("ERROR", "the start command failed");
		return -1;
	}
	if (dfu_out(DFU_DNLOAD, NULL, 0, USB_TIMEOUT_MS) < 0)
		msg("DEBUG", "the empty download failed, as expected while the panel resets");
	msg("INFO", "asked the bootloader to start the firmware");
	usb_close_device();
	kick_bootloader();
	return 0;
}


/**
 * kick_bootloader() - The bootloader's watchdog reset can wait for more bus
 * activity (seen: still there 20 s later, gone at the next request). If it is
 * still on the bus after START_WAIT_MS, reset its USB device: the firmware
 * starts on the bus reset.
 *
 * Side effects: may reset the bootloader's USB device; logs.
 *
 * Return: nothing.
 */
static void
kick_bootloader(void)
{
	int r;

	if (!still_present(BOOT_VID, BOOT_PID, START_WAIT_MS))
		return;
	dev = libusb_open_device_with_vid_pid(ctx, BOOT_VID, BOOT_PID);
	if (dev == NULL) {
		msg("DEBUG", "the bootloader left the bus by itself");
		return;
	}
	r = libusb_reset_device(dev);
	msg(r == 0 || r == LIBUSB_ERROR_NOT_FOUND ? "INFO" : "WARNING",
	    "the bootloader was still there after %d s; reset its USB device to start the "
	    "firmware: %s", START_WAIT_MS / 1000, libusb_error_name(r));
	usb_close_device();
}


/**
 * still_present() - Whether a device is still on the bus after waiting.
 * @vid: Vendor ID.
 * @pid: Product ID.
 * @ms: How long to wait for it to leave.
 *
 * Side effects: lists the USB devices every 100 ms.
 *
 * Return: 1 if it is still there, 0 once it has left.
 */
static int
still_present(int vid, int pid, int ms)
{
	int waited;

	for (waited = 0; waited < ms; waited += 100) {
		if (!device_present(vid, pid))
			return 0;
		sleep_ms(100);
	}
	return 1;
}


/**
 * usb_close_device() - Release and close the device (libusb stays up).
 *
 * Side effects: clears dev and claimed.
 *
 * Return: nothing.
 */
static void
usb_close_device(void)
{
	if (dev != NULL && claimed)
		libusb_release_interface(dev, IFACE);
	if (dev != NULL)
		libusb_close(dev);
	dev = NULL;
	claimed = 0;
}


/**
 * usb_close() - Close the device and stop libusb.
 *
 * Side effects: clears dev, claimed and ctx.
 *
 * Return: nothing.
 */
static void
usb_close(void)
{
	usb_close_device();
	if (ctx != NULL)
		libusb_exit(ctx);
	ctx = NULL;
}
