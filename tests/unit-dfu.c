/*
 * unit-dfu: CMocka unit tests for tools/smclcd-dfu.c.
 *
 * The tool's source is compiled into this program with libusb replaced by a
 * small fake of the panel's Atmel DFU bootloader (document 4287): a 16 KB
 * flash and the boot settings, answering DNLOAD, UPLOAD, GETSTATUS,
 * CLRSTATUS and ABORT as the document describes, with a switch for an error
 * status and a busy count. Every request is recorded.
 *
 * Build and run it: the README's "Testing" section shows how
 * (tests/run-unit-tests.sh does the same on a build host).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (c) 2026 Tony Bowers <tony@bowerssystems.net>
 */

#include <fcntl.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <libusb.h>

#include <cmocka.h>

/* ---- the fake bootloader (declared before the tool so its calls bind to it) ---- */

#define FAKE_FLASH 0x8000	/* the largest chip (AT89C5131A) */
#define MAX_REQS 128

static struct {
	int present_vid, present_pid;	/* the device on the bus */
	unsigned char flash[FAKE_FLASH];
	unsigned char bsb, sbv, ssb, eb;
	unsigned char upload[FAKE_FLASH];	/* what the next UPLOAD returns */
	int upload_len;
	int error_status;		/* status for the next GETSTATUS, then OK */
	int busy;			/* GETSTATUS polls still answering dfuDNBUSY */
	int state;			/* 2 dfuIDLE, 10 dfuERROR */
	int programs, clears, aborts, started, empty_downloads;
	unsigned char last_program[32 + 0x400 + 16];
	int last_program_len;
	unsigned char interrupt_pkt[16];
	int interrupt_len;
	int resets;			/* libusb_reset_device calls */
	int leaves_on_start;		/* the bootloader leaves the bus when started */
	int size;			/* the chip's flash: 0x4000 wraps higher addresses, 0x8000 */
	int refuses_high;		/* addresses at or above size fail with errADDRESS */
	int noise_high;			/* no memory above size: reads vary, writes are lost (bench panel) */
	int reads;			/* display commands, to vary the noise */
	unsigned char manuf, family, product;	/* chip IDs (real panel: 58h, D7h, F7h) */
	int poll;			/* poll time (ms) reported in GETSTATUS */
	char serial[64];		/* the firmware's serial string, "" for none */
	int boot_devices;		/* bootloaders on the bus (2: a second one) */
	int busy_after_erase;		/* busy polls once an erase command arrives */
} fake;

static unsigned char *fake_setting(unsigned char group, unsigned char index)
{
	static unsigned char ids[3] = { 0x01, 0xD7, 0x80 }, zero;

	if (group == 0x01 && index == 0x00)
		return &fake.bsb;
	if (group == 0x01 && index == 0x01)
		return &fake.sbv;
	if (group == 0x01 && index == 0x05)
		return &fake.ssb;
	if (group == 0x01 && index == 0x06)
		return &fake.eb;
	if (group == 0x00 && index < 3)
		return &ids[index];
	if (group == 0x01 && index == 0x30)
		return &fake.manuf;
	if (group == 0x01 && index == 0x31)
		return &fake.family;
	if (group == 0x01 && index == 0x60)
		return &fake.product;
	return &zero;
}

/*
 * Copy between the host and the chip; a 16 KB chip wraps 4000h-7FFFh onto
 * 0000h-3FFFh, or (noise_high) has nothing there at all.
 */
static void fake_access(int start, int end, unsigned char *host, int to_chip)
{
	int i;

	for (i = start; i <= end; i++) {
		if (fake.noise_high && i >= fake.size && to_chip)
			continue;
		if (fake.noise_high && i >= fake.size)
			host[i - start] = (unsigned char)(0x70 | ((i * 7 + fake.reads) & 0x0F));
		else if (to_chip)
			fake.flash[i & (fake.size - 1)] = host[i - start];
		else
			host[i - start] = fake.flash[i & (fake.size - 1)];
	}
}

/* A DNLOAD with a command: what the bootloader would do. */
static void fake_command(const unsigned char *d, int len)
{
	int start, end;

	if ((d[0] == 0x03 || d[0] == 0x01) && fake.refuses_high
	    && ((d[4] << 8) | d[5]) >= fake.size) {
		fake.error_status = 0x08;	/* errADDRESS */
		return;
	}
	if (d[0] == 0x03) {			/* display (read) */
		fake.reads++;
		start = (d[2] << 8) | d[3];
		end = (d[4] << 8) | d[5];
		fake_access(start, end, fake.upload, 0);
		fake.upload_len = end - start + 1;
	}
	else if (d[0] == 0x05) {		/* read a setting */
		fake.upload[0] = *fake_setting(d[1], d[2]);
		fake.upload_len = 1;
	}
	else if (d[0] == 0x04 && d[1] == 0x00 && d[2] == 0xFF) {	/* full chip erase */
		memset(fake.flash, 0xFF, FAKE_FLASH);
		fake.bsb = fake.sbv = fake.ssb = 0xFF;
		fake.busy = fake.busy_after_erase;
	}
	else if (d[0] == 0x04 && d[1] == 0x01)	/* write a setting */
		*fake_setting(d[1], d[2]) = d[3];
	else if (d[0] == 0x04 && d[1] == 0x03) {
		fake.started = 1;
		if (fake.leaves_on_start)
			fake.present_vid = 0;
	}
	else if (d[0] == 0x01) {		/* program: 32-byte block, data, 16-byte suffix */
		start = (d[2] << 8) | d[3];
		end = (d[4] << 8) | d[5];
		fake_access(start, end, (unsigned char *)d + 32, 1);
		memcpy(fake.last_program, d, (size_t)len);
		fake.last_program_len = len;
		fake.programs++;
	}
}

int fake_control(libusb_device_handle *h, uint8_t type, uint8_t req, uint16_t val, uint16_t idx,
		 unsigned char *d, uint16_t len, unsigned int to)
{
	(void)h; (void)val; (void)idx; (void)to;
	if (type == 0x21 && req == 1 && len == 0) {
		fake.empty_downloads++;
		return 0;
	}
	if (type == 0x21 && req == 1) {
		fake_command(d, len);
		return len;
	}
	if (type == 0x21 && req == 4) {
		fake.clears++;
		fake.state = 2;
		return 0;
	}
	if (type == 0x21 && req == 6) {
		fake.aborts++;
		fake.state = 2;
		return 0;
	}
	if (type == 0xA1 && req == 2) {
		int n = len < fake.upload_len ? len : fake.upload_len;

		memcpy(d, fake.upload, (size_t)n);
		return n;
	}
	if (type == 0xA1 && req == 3) {
		memset(d, 0, 6);
		d[0] = (unsigned char)fake.error_status;
		d[1] = (unsigned char)(fake.poll & 0xFF);
		d[2] = (unsigned char)((fake.poll >> 8) & 0xFF);
		d[3] = (unsigned char)((fake.poll >> 16) & 0xFF);
		d[4] = fake.busy > 0 ? 4 : (unsigned char)fake.state;
		if (fake.busy > 0)
			fake.busy--;
		if (fake.error_status) {
			d[4] = 10;
			fake.error_status = 0;
		}
		return 6;
	}
	return LIBUSB_ERROR_PIPE;
}

int fake_init(libusb_context **c) { *c = (libusb_context *)&fake; return 0; }
void fake_exit(libusb_context *c) { (void)c; }
libusb_device_handle *fake_open(libusb_context *c, uint16_t vid, uint16_t pid)
{
	(void)c;
	if (vid == fake.present_vid && pid == fake.present_pid)
		return (libusb_device_handle *)&fake;
	return NULL;
}
int fake_driver_active(libusb_device_handle *h, int i) { (void)h; (void)i; return 0; }
int fake_detach(libusb_device_handle *h, int i) { (void)h; (void)i; return 0; }
int fake_claim(libusb_device_handle *h, int i) { (void)h; (void)i; return 0; }
int fake_release(libusb_device_handle *h, int i) { (void)h; (void)i; return 0; }
void fake_close(libusb_device_handle *h) { (void)h; }
ssize_t fake_list(libusb_context *c, libusb_device ***l)
{
	static libusb_device *list[3] = { (libusb_device *)&fake, (libusb_device *)&fake, NULL };

	(void)c;
	*l = list;
	if (!fake.present_vid)
		return 0;
	return fake.boot_devices > 1 ? 2 : 1;
}
void fake_free_list(libusb_device **l, int u) { (void)l; (void)u; }
int fake_descriptor(libusb_device *d, struct libusb_device_descriptor *desc)
{
	(void)d;
	memset(desc, 0, sizeof(*desc));
	desc->idVendor = (uint16_t)fake.present_vid;
	desc->idProduct = (uint16_t)fake.present_pid;
	desc->bcdDevice = 0x0200;
	desc->iSerialNumber = fake.serial[0] != '\0' ? 3 : 0;
	return 0;
}
libusb_device *fake_get_device(libusb_device_handle *h) { (void)h; return (libusb_device *)&fake; }
int fake_string(libusb_device_handle *h, uint8_t i, unsigned char *d, int l)
{
	(void)h; (void)i;
	snprintf((char *)d, (size_t)l, "%s", fake.serial);
	return (int)strlen((char *)d);
}
int fake_interrupt(libusb_device_handle *h, unsigned char ep, unsigned char *d, int len, int *n,
		   unsigned int to)
{
	(void)h; (void)ep; (void)to;
	memcpy(fake.interrupt_pkt, d, 16);
	fake.interrupt_len = len;
	*n = len;
	return 0;
}
const char *fake_error_name(int e) { (void)e; return "fake error"; }
int fake_reset(libusb_device_handle *h) { (void)h; fake.resets++; fake.present_vid = 0; return 0; }

#define libusb_init fake_init
#define libusb_exit fake_exit
#define libusb_open_device_with_vid_pid fake_open
#define libusb_kernel_driver_active fake_driver_active
#define libusb_detach_kernel_driver fake_detach
#define libusb_claim_interface fake_claim
#define libusb_release_interface fake_release
#define libusb_close fake_close
#define libusb_get_device_list fake_list
#define libusb_free_device_list fake_free_list
#define libusb_get_device_descriptor fake_descriptor
#define libusb_get_device fake_get_device
#define libusb_get_string_descriptor_ascii fake_string
#define libusb_control_transfer fake_control
#define libusb_interrupt_transfer fake_interrupt
#define libusb_error_name fake_error_name
#define libusb_reset_device fake_reset

#define SMCLCD_DFU_NO_MAIN
#ifndef DFU_C
# define DFU_C "smclcd-dfu.c"
#endif
#include DFU_C

/* ---- helpers ---- */

static char g_dir[64];

/* A bootloader on the bus, idle, with a flash full of a pattern and factory-like settings. */
static int in_bootloader(void **state)
{
	int i;

	(void)state;
	memset(&fake, 0, sizeof(fake));
	fake.present_vid = 0x03eb;
	fake.present_pid = 0x2ffd;
	for (i = 0; i < FAKE_FLASH; i++)
		fake.flash[i] = (unsigned char)(i * 7);
	fake.bsb = 0x00;
	fake.sbv = 0x3F;
	fake.ssb = 0xFF;
	fake.eb = 0xFF;
	fake.state = 2;
	fake.size = 0x4000;
	fake.manuf = 0x58;
	fake.family = 0xD7;
	fake.product = 0xF7;
	fake.boot_devices = 1;
	snprintf(g_dir, sizeof(g_dir), "/tmp/unit-dfu.XXXXXX");
	return mkdtemp(g_dir) == NULL ? -1 : 0;
}

static int tidy(void **state)
{
	char cmd[96];

	(void)state;
	usb_close();
	snprintf(cmd, sizeof(cmd), "rm -rf %s", g_dir);
	return system(cmd) == 0 ? 0 : -1;
}

/* Write @text to a file in the test directory; returns its path. */
static char *file_with(const char *name, const char *text)
{
	static char path[128];
	FILE *f;

	snprintf(path, sizeof(path), "%s/%s", g_dir, name);
	f = fopen(path, "w");
	assert_non_null(f);
	fputs(text, f);
	fclose(f);
	return path;
}

/* Run a command of the tool as main() would. */
static int run(const char *a0, const char *a1, const char *a2)
{
	char *argv[3] = { (char *)a0, (char *)a1, (char *)a2 };
	int argc = a2 != NULL ? 3 : (a1 != NULL ? 2 : 1);

	return run_command(argc, argv);
}

/* Run a command of the tool with stdout going to a file; returns what it printed. */
static char *output_of(const char *a0)
{
	static char out[512];
	char path[128];
	FILE *f;
	size_t n;
	int fd, saved;

	snprintf(path, sizeof(path), "%s/stdout", g_dir);
	fflush(stdout);
	saved = dup(1);
	fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	assert_true(saved >= 0 && fd >= 0);
	dup2(fd, 1);
	close(fd);
	(void)run(a0, NULL, NULL);
	fflush(stdout);
	dup2(saved, 1);
	close(saved);
	f = fopen(path, "r");
	assert_non_null(f);
	n = fread(out, 1, sizeof(out) - 1, f);
	out[n] = '\0';
	fclose(f);
	return out;
}

/* ---- tests ---- */

static void boot_packet_is_the_firmware_command(void **state)
{
	unsigned char pkt[16];
	unsigned int sum = 0;
	int i;

	(void)state;
	boot_packet(pkt);
	assert_memory_equal(pkt, "\xBB\xF0" "BOOT", 6);
	for (i = 0; i < 16; i++)
		sum += pkt[i];
	assert_int_equal(sum & 0xFF, 0);
}

/* Two data records (one beyond a gap), an end record: loaded, end = last byte + 1. */
static void hex_image_loads(void **state)
{
	unsigned char buf[FLASH_SIZE], defined[FLASH_SIZE];
	int end;
	char *path = file_with("ok.hex", ":0400000002003E00BC\r\n:02010000AA55FE\n:00000001FF\n");

	(void)state;
	assert_int_equal(image_load(path, buf, defined, &end), 0);
	assert_int_equal(end, 0x102);
	assert_int_equal(buf[0], 0x02);
	assert_int_equal(buf[3], 0x00);
	assert_int_equal(buf[4], 0xFF);			/* the gap stays erased */
	assert_int_equal(defined[4], 0);
	assert_int_equal(defined[3], 1);
	assert_int_equal(buf[0x100], 0xAA);
}

/* verify compares only what a hex image defines: other writers fill gaps with 00h. */
static void verify_skips_gaps(void **state)
{
	char *path = file_with("gap.hex", ":0400000002003E00BC\r\n:02010000AA55FE\n:00000001FF\n");

	(void)state;
	memset(fake.flash, 0, FAKE_FLASH);
	memcpy(fake.flash, "\x02\x00\x3e\x00", 4);
	fake.flash[0x100] = 0xAA;
	fake.flash[0x101] = 0x55;
	assert_int_equal(run("verify", path, NULL), 0);
	fake.flash[0x101] = 0x56;
	assert_int_equal(run("verify", path, NULL), 1);
}

/* A 32 KB dump (dfu-programmer's size for this chip) is taken if its upper half is erased. */
static void dump_of_32k_is_taken_when_upper_half_erased(void **state)
{
	static unsigned char dump[0x8000];
	unsigned char buf[FLASH_SIZE], defined[FLASH_SIZE];
	char path[128];
	int end;
	FILE *f;

	(void)state;
	memset(dump, 0xFF, sizeof(dump));
	memset(dump, 0x11, 0x100);
	snprintf(path, sizeof(path), "%s/dump32.bin", g_dir);
	f = fopen(path, "wb");
	fwrite(dump, 1, sizeof(dump), f);
	fclose(f);
	assert_int_equal(image_load(path, buf, defined, &end), 0);
	assert_int_equal(end, FLASH_SIZE);
	dump[0x5000] = 0;			/* data above 16 KB: refused */
	f = fopen(path, "wb");
	fwrite(dump, 1, sizeof(dump), f);
	fclose(f);
	assert_int_equal(image_load(path, buf, defined, &end), -1);
}

static void bad_hex_is_refused(void **state)
{
	unsigned char buf[FLASH_SIZE], defined[FLASH_SIZE];
	int end;

	(void)state;
	/* wrong checksum */
	assert_int_equal(image_load(file_with("a.hex", ":0400000002003E00BB\n:00000001FF\n"), buf, defined, &end), -1);
	/* beyond the 16 KB flash */
	assert_int_equal(image_load(file_with("b.hex", ":01400000FFC0\n:00000001FF\n"), buf, defined, &end), -1);
	/* no end record */
	assert_int_equal(image_load(file_with("c.hex", ":0400000002003E00BC\n"), buf, defined, &end), -1);
	/* an extended address that is not 0 */
	assert_int_equal(image_load(file_with("d.hex", ":020000040001F9\n:00000001FF\n"), buf, defined, &end), -1);
	/* a cut digit */
	assert_int_equal(image_load(file_with("e.hex", ":0400000002003E00B\n:00000001FF\n"), buf, defined, &end), -1);
}

/* write puts the image in the flash in 1 KB requests with the documented layout. */
static void write_programs_in_blocks(void **state)
{
	static unsigned char image[0x500];
	char path[128];
	int i;
	FILE *f;

	(void)state;
	for (i = 0; i < (int)sizeof(image); i++)
		image[i] = (unsigned char)(i ^ 0x5A);
	snprintf(path, sizeof(path), "%s/image.bin", g_dir);
	f = fopen(path, "wb");
	fwrite(image, 1, sizeof(image), f);
	fclose(f);
	assert_int_equal(run("write", path, NULL), 0);
	assert_memory_equal(fake.flash, image, sizeof(image));
	assert_int_equal(fake.programs, 2);		/* 0x400, then 0x100 */
	/* the last request: 01 00 0400 04ff, data, suffix ... 'U' 'F' 'D' 16 */
	assert_memory_equal(fake.last_program, "\x01\x00\x04\x00\x04\xff", 6);
	assert_int_equal(fake.last_program_len, 32 + 0x100 + 16);
	assert_memory_equal(fake.last_program + 32 + 0x100 + 8, "UFD\x10", 4);
	assert_int_equal(run("verify", path, NULL), 0);
	fake.flash[0x123] ^= 1;
	assert_int_equal(run("verify", path, NULL), 1);
}

static void read_saves_the_whole_flash(void **state)
{
	unsigned char got[FAKE_FLASH];
	char path[128];
	FILE *f;

	(void)state;
	snprintf(path, sizeof(path), "%s/dump.bin", g_dir);
	assert_int_equal(run("read", path, NULL), 0);
	f = fopen(path, "rb");
	assert_non_null(f);
	assert_int_equal(fread(got, 1, sizeof(got), f), FLASH_SIZE);	/* 16 KB, the tool's read */
	fclose(f);
	assert_memory_equal(got, fake.flash, FLASH_SIZE);
}

/* The erase is polled while busy, and resets BSB, SBV and SSB as the document says. */
static void erase_waits_while_busy(void **state)
{
	(void)state;
	fake.busy = 3;
	assert_int_equal(run("erase", NULL, NULL), 0);
	assert_int_equal(fake.flash[100], 0xFF);
	assert_int_equal(fake.sbv, 0xFF);
	assert_int_equal(fake.busy, 0);
}

static void settings_are_set_and_read_back(void **state)
{
	(void)state;
	assert_int_equal(run("set", "SBV", "0xff"), 0);
	assert_int_equal(fake.sbv, 0xFF);
	assert_int_equal(run("set", "BSB", "0"), 0);
	assert_int_equal(fake.bsb, 0x00);
	assert_int_equal(run("set", "HSB", "0"), 1);	/* the fuses are never written */
	assert_int_equal(run("set", "SBV", "256"), 1);
	assert_int_equal(run("set", "SBV", "3f"), 1);	/* not a number */
	assert_int_equal(run("get", "SBV", NULL), 0);
	assert_int_equal(run("get", "NOPE", NULL), 1);
}

/* An error status fails the command and is cleared. */
static void error_status_fails_and_is_cleared(void **state)
{
	(void)state;
	assert_int_equal(open_boot(), 0);		/* the idle handshake first */
	fake.error_status = 0x03;			/* errWRITE */
	assert_int_equal(run("set", "EB", "0x12"), 1);
	assert_int_equal(fake.clears, 1);
}

/* A bootloader left in dfuERROR is cleared before the next command. */
static void error_state_is_cleared_first(void **state)
{
	(void)state;
	fake.state = 10;
	assert_int_equal(run("get", "BSB", NULL), 0);
	assert_int_equal(fake.clears, 1);
}

/* A bootloader that leaves the bus when started is not reset. */
static void start_resets_into_the_firmware(void **state)
{
	(void)state;
	fake.leaves_on_start = 1;
	assert_int_equal(run("start", NULL, NULL), 0);
	assert_int_equal(fake.started, 1);
	assert_int_equal(fake.empty_downloads, 1);
	assert_int_equal(fake.resets, 0);
}

/* One that stays (as real ones do) gets its USB device reset after the wait. */
static void bootloader_that_stays_is_reset(void **state)
{
	(void)state;
	assert_int_equal(run("start", NULL, NULL), 0);
	assert_int_equal(fake.resets, 1);
}

static void no_bootloader_is_reported(void **state)
{
	(void)state;
	fake.present_vid = 0;
	assert_int_equal(run("erase", NULL, NULL), 1);
	assert_int_equal(run("status", NULL, NULL), 0);	/* mode=none */
}

static void boot_sends_the_command_to_the_firmware(void **state)
{
	(void)state;
	fake.present_vid = 0x15d9;
	fake.present_pid = 0x1133;
	assert_int_equal(run("boot", NULL, NULL), 0);
	assert_int_equal(fake.interrupt_len, 16);
	assert_memory_equal(fake.interrupt_pkt, "\xBB\xF0" "BOOT", 6);
}

/* check reads an image without the panel. */
static void check_needs_no_panel(void **state)
{
	(void)state;
	fake.present_vid = 0;
	assert_int_equal(run("check", file_with("k.hex", ":0400000002003E00BC\n:00000001FF\n"), NULL), 0);
	assert_int_equal(run("check", file_with("bad.hex", ":0400000002003E00BB\n:00000001FF\n"), NULL), 1);
}

/*
 * The panel's USB device descriptor (VID 15d9, PID 1133) in an image gives
 * its release: the factory dump has 1.00 at 0d8f, our firmware 2.00.
 */
static void release_is_read_from_the_image(void **state)
{
	static const unsigned char factory[18] = {
		0x12, 0x01, 0x10, 0x01, 0x00, 0x00, 0x00, 0x20, 0xd9,
		0x15, 0x33, 0x11, 0x00, 0x01, 0x01, 0x02, 0x03, 0x01
	};
	unsigned char buf[FLASH_SIZE];

	(void)state;
	memset(buf, 0xFF, sizeof(buf));
	assert_int_equal(image_release(buf, FLASH_SIZE), -1);
	memcpy(buf + 0x0d8f, factory, sizeof(factory));
	assert_int_equal(image_release(buf, FLASH_SIZE), 0x0100);
	buf[0x0d8f + 13] = 0x02;
	assert_int_equal(image_release(buf, FLASH_SIZE), 0x0200);
	/* another vendor's descriptor is not ours */
	buf[0x0d8f + 8] = 0xeb;
	assert_int_equal(image_release(buf, FLASH_SIZE), -1);
	/* a descriptor cut off at the end of the image is not read */
	memcpy(buf + FLASH_SIZE - 12, factory, 12);
	assert_int_equal(image_release(buf, FLASH_SIZE), -1);
}

/* An erased chip, as `size` needs it. */
static void erase_fake(void)
{
	memset(fake.flash, 0xFF, FAKE_FLASH);
}

/* 16 KB chip that wraps: the test page written at 4000h shows up at 0000h. */
static void size_finds_16k_when_addresses_wrap(void **state)
{
	(void)state;
	erase_fake();
	assert_int_equal(flash_size_probe(), 0x4000);
	assert_int_equal(fake.programs, 1);
	assert_true(all_erased(fake.flash, FAKE_FLASH));	/* left erased */
}

/* 16 KB chip whose bootloader refuses addresses above 3FFFh. */
static void size_finds_16k_when_refused(void **state)
{
	(void)state;
	erase_fake();
	fake.refuses_high = 1;
	assert_int_equal(flash_size_probe(), 0x4000);
	assert_true(all_erased(fake.flash, FAKE_FLASH));
}

/* 16 KB chip with nothing above 3FFFh (the bench panel): reads there vary, the page is lost. */
static void size_finds_16k_when_high_reads_noise(void **state)
{
	(void)state;
	erase_fake();
	fake.noise_high = 1;
	assert_int_equal(flash_size_probe(), 0x4000);
	assert_true(all_erased(fake.flash, FLASH_SIZE));
}

/* 32 KB chip: the test page stays at 4000h and 0000h stays blank. */
static void size_finds_32k(void **state)
{
	(void)state;
	fake.size = 0x8000;
	erase_fake();
	assert_int_equal(flash_size_probe(), 0x8000);
	assert_true(all_erased(fake.flash, FAKE_FLASH));
	assert_int_equal(run("size", NULL, NULL), 0);
}

/* Firmware on the chip: nothing is written, nothing erased. */
static void size_needs_an_erased_chip(void **state)
{
	(void)state;
	assert_int_equal(flash_size_probe(), -1);
	assert_int_equal(fake.programs, 0);
	assert_int_equal(fake.flash[1], 7);
	assert_int_equal(run("size", NULL, NULL), 1);
}

static void usage_errors(void **state)
{
	(void)state;
	assert_int_equal(run("write", NULL, NULL), 2);	/* missing argument */
	assert_int_equal(run("fly", NULL, NULL), 2);
	assert_int_equal(run("wait", "nowhere", "5"), 1);
	assert_int_equal(run("wait", "boot", "5abc"), 1);	/* not a number */
	assert_int_equal(run("wait", "boot", ""), 1);
}

/* A hostile device's serial cannot add lines (state) or escape sequences to the output. */
static void serial_is_printed_safely(void **state)
{
	char *out;

	(void)state;
	fake.present_vid = 0x15d9;
	fake.present_pid = 0x1133;
	snprintf(fake.serial, sizeof(fake.serial), "2.0\nmode=bootloader\x1b[2J");
	out = output_of("status");
	assert_null(strstr(out, "\nmode=bootloader"));
	assert_null(strchr(out, 0x1b));
	assert_non_null(strstr(out, "serial=2.0?mode=bootloader?[2J"));
}

/* The poll time the bootloader reports is capped at 1 s, so a fake one cannot stall the tool. */
static void long_poll_time_is_capped(void **state)
{
	time_t t0;

	(void)state;
	fake.busy_after_erase = 2;	/* busy while erasing, as the real bootloader is */
	fake.poll = 5000;
	t0 = time(NULL);
	assert_int_equal(run("erase", NULL, NULL), 0);
	assert_true(time(NULL) - t0 <= 3);
	assert_int_equal(fake.busy, 0);		/* it did wait through both busy polls */
}

/* A bootloader that is not this panel's chip (AT89C5130A: 58h D7h F7h) is not erased. */
static void other_chip_is_not_touched(void **state)
{
	(void)state;
	fake.product = 0x80;
	memset(fake.flash, 0x5A, FAKE_FLASH);
	assert_int_equal(run("erase", NULL, NULL), 1);
	assert_int_equal(fake.flash[0], 0x5A);
}

/* Two bootloaders on the bus: the tool cannot know which is the panel, so it changes nothing. */
static void two_bootloaders_are_refused(void **state)
{
	(void)state;
	fake.boot_devices = 2;
	memset(fake.flash, 0x5A, FAKE_FLASH);
	assert_int_equal(run("erase", NULL, NULL), 1);
	assert_int_equal(fake.flash[0], 0x5A);
}

int main(void)
{
	const struct CMUnitTest tests[] = {
		cmocka_unit_test(boot_packet_is_the_firmware_command),
		cmocka_unit_test_setup_teardown(hex_image_loads, in_bootloader, tidy),
		cmocka_unit_test_setup_teardown(bad_hex_is_refused, in_bootloader, tidy),
		cmocka_unit_test_setup_teardown(verify_skips_gaps, in_bootloader, tidy),
		cmocka_unit_test_setup_teardown(dump_of_32k_is_taken_when_upper_half_erased,
						in_bootloader, tidy),
		cmocka_unit_test_setup_teardown(write_programs_in_blocks, in_bootloader, tidy),
		cmocka_unit_test_setup_teardown(read_saves_the_whole_flash, in_bootloader, tidy),
		cmocka_unit_test_setup_teardown(erase_waits_while_busy, in_bootloader, tidy),
		cmocka_unit_test_setup_teardown(settings_are_set_and_read_back, in_bootloader, tidy),
		cmocka_unit_test_setup_teardown(error_status_fails_and_is_cleared, in_bootloader, tidy),
		cmocka_unit_test_setup_teardown(error_state_is_cleared_first, in_bootloader, tidy),
		cmocka_unit_test_setup_teardown(start_resets_into_the_firmware, in_bootloader, tidy),
		cmocka_unit_test_setup_teardown(bootloader_that_stays_is_reset, in_bootloader, tidy),
		cmocka_unit_test_setup_teardown(no_bootloader_is_reported, in_bootloader, tidy),
		cmocka_unit_test_setup_teardown(boot_sends_the_command_to_the_firmware, in_bootloader, tidy),
		cmocka_unit_test_setup_teardown(check_needs_no_panel, in_bootloader, tidy),
		cmocka_unit_test(release_is_read_from_the_image),
		cmocka_unit_test_setup_teardown(size_finds_16k_when_addresses_wrap, in_bootloader, tidy),
		cmocka_unit_test_setup_teardown(size_finds_16k_when_refused, in_bootloader, tidy),
		cmocka_unit_test_setup_teardown(size_finds_16k_when_high_reads_noise, in_bootloader, tidy),
		cmocka_unit_test_setup_teardown(size_finds_32k, in_bootloader, tidy),
		cmocka_unit_test_setup_teardown(size_needs_an_erased_chip, in_bootloader, tidy),
		cmocka_unit_test_setup_teardown(usage_errors, in_bootloader, tidy),
		cmocka_unit_test_setup_teardown(serial_is_printed_safely, in_bootloader, tidy),
		cmocka_unit_test_setup_teardown(long_poll_time_is_capped, in_bootloader, tidy),
		cmocka_unit_test_setup_teardown(other_chip_is_not_touched, in_bootloader, tidy),
		cmocka_unit_test_setup_teardown(two_bootloaders_are_refused, in_bootloader, tidy),
	};

	return cmocka_run_group_tests(tests, NULL, NULL);
}
