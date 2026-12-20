/** \file server/drivers/smclcd.c
 * LCDd \c smclcd driver for the Supermicro USB character LCD found in
 * Supermicro "LCD solution" modules MCP-210-00007 (1U bezel), MCP-210-00033
 * (front panel) and MCP-220-00095-0B (5.25" tray), USB ID 15d9:1133.
 *
 * The panel is a 2x16 HD44780-compatible character display with a backlight
 * and six keys (Up, Down, Left, Right, Enter, Cancel) behind a small USB HID
 * microcontroller. All traffic is 16-byte interrupt transfers:
 *
 * \verbatim
 * byte 0      report ID: 0xBB host->device, 0xAA device->host
 * byte 1      command group (1 revision, 2 LCD, 3 key, 7 backlight;
 *             firmware 2.x adds 9 brightness, 0A release/keepalive, 0B time)
 * byte 2      sub-command / argument
 * byte 3..14  payload, zero padded
 * byte 15     checksum: all 16 bytes sum to 0 (mod 256)
 * \endverbatim
 *
 * The panel is removable. LCDd starts even when it is not connected, and the
 * driver reopens it whenever it is plugged in again: every SMC_RECONNECT_MS
 * while it is missing, the next flush or key poll looks for it.
 *
 * Firmware 2.x (our own, see PROTOCOL.md) adds a backlight level, an idle
 * clock and a keepalive. The driver sends those commands only after the
 * revision reply says 2.x, so the factory firmware (1.2) and a panel that did
 * not answer get exactly what they always got. On 2.x: Brightness and
 * OffBrightness set the backlight level (OffBrightness above 0 dims instead
 * of switching off), a keepalive goes out every SMC_KEEPALIVE_MS and the
 * time of day every SMC_TIME_SYNC_MS, the screen is redrawn when the panel
 * says it was idle, and close() hands the panel back to its idle clock
 * instead of switching it off.
 *
 * Input uses one asynchronous interrupt transfer that is always pending, so
 * no key report is lost to a cancelled read; get_key() only collects what has
 * arrived. Output uses short synchronous transfers.
 *
 * Diagnostics: at ReportLevel 4 the driver logs its version, the libusb
 * version and where the panel is (USB port path, speed, device release,
 * firmware); at 5 every packet. Problems are warnings or errors and so show
 * at LCDd's default level: slow writes (rate-limited), failed transfers,
 * disconnects and reconnects, and on exit a line with the run's totals if
 * anything went wrong. get_info() (LCDd's "info" command) shows the same
 * totals at any time. libusb's own logging is enabled with LIBUSB_DEBUG.
 *
 * The protocol was worked out from the vendor's LCD library (shipped with
 * the LCD utilities for Supermicro servers); see
 * PROTOCOL.md in the driver's source repository for the full description.
 */

/*-
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Copyright (c) 2026 Tony Bowers <tony@bowerssystems.net>
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the Free
 * Software Foundation; either version 2 of the License, or (at your option)
 * any later version. Refer to the COPYING file distributed with this package.
 *
 * Not affiliated with or endorsed by Super Micro Computer, Inc.
 */

#ifdef HAVE_CONFIG_H
# include "config.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include <pwd.h>
#include <signal.h>
#include <libusb.h>

#include "lcd.h"
#include "lcd_lib.h"
#include "adv_bignum.h"		/* the b__XXXXX glyph macros (the font is our own) */
#include "shared/report.h"
#include "smclcd.h"

/* LCDproc's HD44780 character maps, including the Cyrillic ones. */
#define EXTRA_CHARMAPS 1
#include "hd44780-charmap.h"

/* Logged at start-up and shown by get_info(), so bug reports name the build. */
#define SMC_DRIVER_VERSION	"2.0.1"

#define SMC_VENDOR_ID		0x15d9
#define SMC_PRODUCT_ID		0x1133
#define SMC_CONFIGURATION	1
#define SMC_INTERFACE		0
#define SMC_EP_OUT		0x02
#define SMC_EP_IN		0x81
#define SMC_PACKET_LEN		16
#define SMC_DUMP_LEN		(3 * SMC_PACKET_LEN + 1)	/* hexdump() text incl. NUL */

#define SMC_WRITE_TIMEOUT	100	/* ms (the vendor library uses 50) */
/*
 * While (re)connecting. The first transfer after opening the panel can take
 * longer than 100 ms, e.g. behind VM USB passthrough (seen on the CE 2.7.0
 * test VM: the first init command timed out, the retry 2 s later worked).
 */
#define SMC_CONNECT_WRITE_TIMEOUT 1000	/* ms */
#define SMC_CONNECT_WRITE_TRIES	3	/* timed-out writes retried while connecting */
#define SMC_REPLY_WAIT_MS	300	/* wait this long for the firmware revision */
#define SMC_QUEUE_LEN		16	/* input reports buffered between key polls */
#define SMC_RECONNECT_MS	2000	/* look for a missing panel this often */
#define SMC_REMIND_TRIES	150	/* repeat "still missing" every this many tries */
#define SMC_MAX_ERRORS		20	/* USB errors in a row before reopening */
#define SMC_CANCEL_WAIT_MS	1000	/* wait this long for a cancelled transfer */
#define SMC_MAX_HOLD_MS		30000	/* stop auto-repeat if no release after this */
/* Firmware 2.x idles after 5 s without a keepalive and wants one at least every second. */
#define SMC_KEEPALIVE_MS	500
#define SMC_TIME_SYNC_MS	60000	/* the panel's clock gains about 10 s a day */
/*
 * A write normally completes within one or two USB frames (a few ms). One
 * that takes half the write timeout or more is counted as slow and warned
 * about, at most once per SMC_SLOW_REPORT_MS: it points at a hub, cable,
 * power or VM passthrough problem before writes start failing outright.
 */
#define SMC_SLOW_WRITE_MS	(SMC_WRITE_TIMEOUT / 2)
#define SMC_SLOW_REPORT_MS	600000	/* 10 min */

#define SMC_REPORT_OUT		0xBB
#define SMC_REPORT_IN		0xAA

#define SMC_GRP_REVISION	0x01
#define SMC_GRP_LCD		0x02
#define SMC_GRP_KEY		0x03
#define SMC_GRP_BACKLIGHT	0x07
#define SMC_GRP_BRIGHTNESS	0x09	/* firmware 2.x: backlight level while on */
#define SMC_GRP_CONTROL		0x0A	/* firmware 2.x: release or keepalive */
#define SMC_GRP_TIME		0x0B	/* firmware 2.x: time of day for the idle clock */
#define SMC_CTL_RELEASE		0x00
#define SMC_CTL_KEEPALIVE	0x01
#define SMC_REVISION_2		0x0200	/* the first revision with the commands above */

#define SMC_LCD_INSTR		0x00
#define SMC_LCD_DATA		0x02

/*
 * Data packets are NUL terminated, so at most 11 bytes go in one packet
 * (the vendor library never sends more) and a byte value of 0 can never be
 * sent as data.
 */
#define SMC_DATA_MAX		11

/* HD44780 instructions */
#define HD_CLEAR		0x01
#define HD_ENTRYMODE_INC	0x06
#define HD_DISPLAY_OFF		0x08	/* no pixels driven; DDRAM kept */
#define HD_DISPLAY_ON		0x0C
#define HD_CURSOR_ON		0x02
#define HD_BLINK_ON		0x01
#define HD_SET_CGRAM		0x40
#define HD_SET_DDRAM		0x80
#define HD_LINE2_OFFSET		0x40

/*
 * CGRAM bits 5-7 are not displayed on a 5x8 font. Setting them keeps an
 * empty pixel row from being a 0 byte, which would end the data packet.
 */
#define CGRAM_UNUSED_BITS	0xE0

#define SMC_WIDTH		16
#define SMC_HEIGHT		2
#define SMC_CELLWIDTH		5
#define SMC_CELLHEIGHT		8
#define NUM_CCs			8
#define NUM_KEYS		6

#define DEFAULT_REPEAT_DELAY	500	/* ms */
#define DEFAULT_REPEAT_INTERVAL	300	/* ms */
#define MAX_REPEAT_MS		3000
#define DEFAULT_CHARMAP		"hd44780_default"
#define DEFAULT_BRIGHTNESS	1000	/* promille, as LCDd counts it */
#define DEFAULT_OFFBRIGHTNESS	0
#define MAX_BRIGHTNESS		1000

/** Config key and default LCDd key name, indexed by the panel's key number. */
static const struct {
	const char *config_key;
	const char *default_name;
} key_defaults[NUM_KEYS] = {
	{ "KeyMap_Up",     "Up" },
	{ "KeyMap_Right",  "Right" },
	{ "KeyMap_Left",   "Left" },
	{ "KeyMap_Down",   "Down" },
	{ "KeyMap_Enter",  "Enter" },
	{ "KeyMap_Cancel", "Escape" },
};

typedef struct {
	unsigned char data[SMC_CELLHEIGHT];
	int dirty;		/**< needs uploading on the next flush */
} CustomChar;

/** Private data for the smclcd driver */
typedef struct smclcd_private_data {
	libusb_context *ctx;
	libusb_device_handle *udh;
	int kernel_detached;		/**< we detached the kernel HID driver */

	int connected;			/**< panel open, claimed and initialized */
	int lost;			/**< a USB call found the panel gone or failing */
	long long next_connect_ms;	/**< earliest time for the next connect attempt */
	unsigned long connect_tries;	/**< attempts since the panel went missing */
	long long missing_since_ms;	/**< when it went missing (or LCDd started without it) */
	int connect_errors;		/**< open/claim errors since then (1st is logged) */

	struct libusb_transfer *in_xfer;	/**< the always-pending input transfer */
	unsigned char in_buf[SMC_PACKET_LEN];
	int in_busy;			/**< in_xfer submitted, callback not run yet */
	int stopping;			/**< disconnecting: do not resubmit in_xfer */
	unsigned char queue[SMC_QUEUE_LEN][SMC_PACKET_LEN];	/**< key reports */
	int q_head;
	int q_count;
	unsigned long q_dropped;

	int width;
	int height;
	unsigned char *framebuf;
	unsigned char *lstframe;	/**< what is currently on the display */
	CGmode ccmode;
	CustomChar cc[NUM_CCs];
	int charmap;			/**< index into available_charmaps[] */
	int backlight;			/**< last state sent, -1 = unknown */
	int brightness;			/**< Brightness (backlight on), promille */
	int offbrightness;		/**< OffBrightness (backlight off), promille */
	int level_sent;			/**< firmware 2.x: last level sent, -1 = unknown */
	long long last_keepalive_ms;	/**< firmware 2.x: last keepalive sent */
	long long last_time_ms;		/**< firmware 2.x: last time of day sent */
	int cursor_x;			/**< requested cursor, 0-based */
	int cursor_y;
	int cursor_type;
	int cursor_sent;		/**< last display control sent, -1 = unknown */
	int cursor_addr;		/**< DDRAM address the cursor sits at, -1 = unknown */

	char *keymap[NUM_KEYS];
	int held_key;			/**< panel key number held down, -1 = none */
	long long held_since_ms;
	long long next_repeat_ms;
	int repeat_delay;
	int repeat_interval;

	int write_errors;		/**< consecutive failed writes */
	int read_errors;		/**< consecutive failed reads */
	unsigned long good_reads;	/**< input reports received */
	int revision;			/**< firmware revision, -1 = unknown */
	int revision_pending;		/**< waiting for the revision reply */
	int in_usb;			/**< inside a libusb call (usb_enter() depth) */
	int closing;			/**< close() has started */
	char libusb_ver[32];		/**< libusb version, for messages */
	char usb_where[80];		/**< where the panel was last found, for messages */
	unsigned int usb_release;	/**< bcdDevice of the panel last found */

	/* Totals for this LCDd run: logged on exit and shown by get_info(). */
	long long start_ms;
	unsigned long n_sent;		/**< packets sent */
	unsigned long n_write_errors;	/**< failed writes (a missing panel not counted) */
	unsigned long n_read_errors;	/**< failed reads (a missing panel not counted) */
	unsigned long n_reconnects;	/**< times the panel came back */
	long long longest_outage_ms;
	unsigned long n_dropped;	/**< key reports dropped, queue full */
	unsigned long n_slow;		/**< writes taking SMC_SLOW_WRITE_MS or more */
	long long slowest_ms;		/**< slowest write while connected */
	unsigned long n_slow_reported;	/**< n_slow at the last slow-write warning */
	long long next_slow_report_ms;

	char info[768];			/**< get_info() text; fits the longest case */
} PrivateData;

/* lcd_logical_driver Variables */
MODULE_EXPORT char *api_version = API_VERSION;
MODULE_EXPORT int stay_in_foreground = 0;
MODULE_EXPORT int supports_multiple = 0;
MODULE_EXPORT char *symbol_prefix = "smclcd_";


static long long
now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}


/**
 * Describe a libusb return code. libusb_error_name() is used rather than
 * libusb_strerror(), which older FreeBSD libusb versions do not have.
 */
static const char *
usb_err_text(int ret)
{
	return libusb_error_name(ret);
}


/** Describe an asynchronous transfer status. */
static const char *
xfer_status_text(enum libusb_transfer_status status)
{
	switch (status) {
	case LIBUSB_TRANSFER_COMPLETED:	return "completed";
	case LIBUSB_TRANSFER_ERROR:	return "transfer error";
	case LIBUSB_TRANSFER_TIMED_OUT:	return "timed out";
	case LIBUSB_TRANSFER_CANCELLED:	return "cancelled";
	case LIBUSB_TRANSFER_STALL:	return "endpoint stalled";
	case LIBUSB_TRANSFER_NO_DEVICE:	return "device disconnected";
	case LIBUSB_TRANSFER_OVERFLOW:	return "overflow";
	}
	return "unknown status";
}


static const char *
usb_speed_text(int speed)
{
	switch (speed) {
	case LIBUSB_SPEED_LOW:		return "low speed";
	case LIBUSB_SPEED_FULL:		return "full speed";
	case LIBUSB_SPEED_HIGH:		return "high speed";
	case LIBUSB_SPEED_SUPER:	return "super speed";
	}
	return "unknown speed";
}


/** Format a duration roughly ("42 s", "17 min", "5 h", "12 d"). */
static void
fmt_duration(long long ms, char *out, size_t size)
{
	long long s = (ms > 0) ? ms / 1000 : 0;

	if (s < 120)
		snprintf(out, size, "%lld s", s);
	else if (s < 2 * 3600)
		snprintf(out, size, "%lld min", s / 60);
	else if (s < 2 * 86400)
		snprintf(out, size, "%lld h", s / 3600);
	else
		snprintf(out, size, "%lld d", s / 86400);
}


/**
 * Describe where a USB device is: "USB bus 1 port 2.3 (address 5, full
 * speed)". The port path stays the same when the panel is replugged into the
 * same socket; the address does not.
 */
static void
usb_location(libusb_device *dev, char *out, size_t size)
{
	uint8_t ports[8];
	size_t len;
	int i, n;

	n = libusb_get_port_numbers(dev, ports, sizeof(ports));
	snprintf(out, size, "USB bus %d port ", libusb_get_bus_number(dev));
	len = strlen(out);
	if (n <= 0)
		snprintf(out + len, size - len, "unknown");
	for (i = 0; i < n; i++) {
		len = strlen(out);
		snprintf(out + len, size - len, "%s%u", i ? "." : "", (unsigned)ports[i]);
	}
	len = strlen(out);
	snprintf(out + len, size - len, " (address %d, %s)", libusb_get_device_address(dev),
		 usb_speed_text(libusb_get_device_speed(dev)));
}


/** The run's totals as one line, for the exit message and get_info(). */
static void
smc_totals_text(PrivateData *p, char *out, size_t size)
{
	char up[32], outage[32];

	fmt_duration(now_ms() - p->start_ms, up, sizeof(up));
	fmt_duration(p->longest_outage_ms, outage, sizeof(outage));
	snprintf(out, size, "up %s, %lu packets sent, %lu reports received, "
		 "%lu write errors, %lu read errors, %lu reconnects (longest outage %s), "
		 "slowest write %lld ms (%lu slow, %d ms or more), %lu key reports dropped",
		 up, p->n_sent, p->good_reads, p->n_write_errors, p->n_read_errors,
		 p->n_reconnects, outage, p->slowest_ms, p->n_slow, SMC_SLOW_WRITE_MS,
		 p->n_dropped);
}


/*
 * Format a packet as "bb 02 00 ..." into out (SMC_DUMP_LEN bytes).
 * The buffer used to be 3 * SMC_PACKET_LEN bytes; sprintf's terminating NUL
 * for the last byte then landed one byte past it, on the caller's stack, and
 * on FreeBSD/clang that byte was pkt[0] in smc_send(): every packet went out
 * with report ID 0x00 and a bad checksum while the log showed 0xBB.
 */
static void
hexdump(const unsigned char *pkt, char *out)
{
	int i;

	for (i = 0; i < SMC_PACKET_LEN; i++)
		snprintf(out + 3 * i, SMC_DUMP_LEN - 3 * i, "%02x ", pkt[i]);
	out[3 * SMC_PACKET_LEN - 1] = '\0';
}


/**
 * Sum of all 16 bytes; a well-formed packet sums to 0 mod 256.
 * Reads through a volatile pointer: smc_send() has just written every byte,
 * so without it the compiler proves the integrity check false and deletes it
 * (seen with clang 19), which would defeat its purpose of catching stray
 * writes like the old hexdump overflow.
 */
static unsigned char
pkt_sum(const volatile unsigned char *pkt)
{
	unsigned char sum = 0;
	int i;

	for (i = 0; i < SMC_PACKET_LEN; i++)
		sum += pkt[i];
	return sum;
}


/** Forget what we believe is on the display so the next flush rewrites it. */
static void
invalidate_display(PrivateData *p)
{
	int i;

	memset(p->lstframe, 0, p->width * p->height);
	for (i = 0; i < NUM_CCs; i++)
		p->cc[i].dirty = 1;
	p->backlight = -1;
	p->level_sent = -1;
	p->cursor_sent = -1;
	p->cursor_addr = -1;
}


/**
 * Advice appended to "not found", open, claim and detach errors. LCDd opens
 * the panel as root and then drops to an unprivileged user (nobody on
 * pfSense). After that, a replugged panel is not even listed by libusb
 * (FreeBSD), let alone openable, unless the devd rule (FreeBSD) or udev rule
 * (Linux) that ships with this driver gave that user access to it.
 * Empty while running as root.
 */
static const char *
privilege_hint(void)
{
	static char hint[240];
	struct passwd *pw;
	uid_t uid = geteuid();

	if (uid == 0)
		return "";
	pw = getpwuid(uid);
	snprintf(hint, sizeof(hint), "; note: LCDd now runs as %s (uid %u), not root, and "
		 "can only see and open a (re)plugged panel if the driver's devd rule "
		 "(FreeBSD: smclcd.conf) or udev rule (Linux) is installed",
		 pw != NULL ? pw->pw_name : "an unprivileged user", (unsigned)uid);
	return hint;
}


/**
 * Log level for an error while (re)connecting: the first one since the
 * panel went missing is an error, repeats every SMC_RECONNECT_MS are debug.
 */
static int
connect_err_level(PrivateData *p)
{
	return (p->connect_errors++ == 0) ? RPT_ERR : RPT_DEBUG;
}


/*
 * LCDd shuts down from inside its SIGINT/SIGTERM handler (and SIGHUP's, in
 * the foreground), calling close() at once. When that interrupts a libusb
 * call, close()'s own transfers fail with LIBUSB_ERROR_BUSY (libusb refuses
 * to re-enter event handling), so the panel is not switched off, and
 * libusb_exit() then aborts LCDd on a mutex that is still locked (seen with
 * Linux libusb 1.0.27: about 1 shutdown in 10 while LCDd was redrawing).
 * So those signals are held off for the few ms each libusb call takes; one
 * that arrives meanwhile is delivered as soon as the call returns, where
 * close() works normally. LCDd itself is single-threaded; libusb's own
 * thread is kept from receiving the signals in smclcd_init().
 */
static void
usb_enter(PrivateData *p, sigset_t *saved)
{
	sigset_t block;

	sigemptyset(&block);
	sigaddset(&block, SIGINT);
	sigaddset(&block, SIGTERM);
	sigaddset(&block, SIGHUP);
	sigprocmask(SIG_BLOCK, &block, saved);
	p->in_usb++;
}

static void
usb_leave(PrivateData *p, const sigset_t *saved)
{
	p->in_usb--;
	sigprocmask(SIG_SETMASK, saved, NULL);
}


/**
 * Count a write that took SMC_SLOW_WRITE_MS or more and warn about it, at
 * most once per SMC_SLOW_REPORT_MS (the exit totals include the rest).
 */
static void
smc_slow_write(Driver *drvthis, long long ms)
{
	PrivateData *p = drvthis->private_data;
	long long now = now_ms();

	p->n_slow++;
	if (now < p->next_slow_report_ms)
		return;
	report(RPT_WARNING, "%s: slow USB write to the display: %lld ms (normally a few ms; "
	       "writes fail at %d ms); %lu slow write(s) so far (%lu since the last report), "
	       "slowest %lld ms. This points at a USB hub, cable, power or virtual machine "
	       "passthrough problem; repeats are reported at most every %d min",
	       drvthis->name, ms, SMC_WRITE_TIMEOUT, p->n_slow, p->n_slow - p->n_slow_reported,
	       p->slowest_ms, SMC_SLOW_REPORT_MS / 60000);
	p->n_slow_reported = p->n_slow;
	p->next_slow_report_ms = now + SMC_SLOW_REPORT_MS;
}


/**
 * Build a command packet: report ID, group, argument, payload, zero padding
 * and the checksum that makes all 16 bytes sum to 0.
 * \param pkt      Where to build it (SMC_PACKET_LEN bytes).
 * \param group    Command group (byte 1).
 * \param arg      Sub-command or argument (byte 2).
 * \param payload  Bytes 3.. (may be NULL when len is 0).
 * \param len      Payload length, 0 to SMC_PACKET_LEN - 4 (checked by the caller).
 * Side effects: writes pkt.
 */
static void
smc_build_packet(unsigned char *pkt, unsigned char group, unsigned char arg,
		 const unsigned char *payload, int len)
{
	unsigned char sum = 0;
	int i;

	memset(pkt, 0, SMC_PACKET_LEN);
	pkt[0] = SMC_REPORT_OUT;
	pkt[1] = group;
	pkt[2] = arg;
	if (len > 0)
		memcpy(pkt + 3, payload, len);
	for (i = 0; i < SMC_PACKET_LEN - 1; i++)
		sum += pkt[i];
	pkt[SMC_PACKET_LEN - 1] = (unsigned char)(0x100 - sum);
}


/**
 * Check the buffer that is actually handed to libusb, after all formatting,
 * so a corrupted packet is reported instead of silently ignored by the panel.
 * \param pkt   The built packet.
 * \param dump  Its hexdump as built.
 * \retval 0    Intact.
 * \retval -1   Corrupted (logged as an internal error).
 * Side effects: logs.
 */
static int
smc_check_packet(Driver *drvthis, const unsigned char *pkt, const char *dump)
{
	char wire[SMC_DUMP_LEN];

	if (((const volatile unsigned char *)pkt)[0] == SMC_REPORT_OUT && pkt_sum(pkt) == 0)
		return 0;
	hexdump(pkt, wire);
	report(RPT_ERR, "%s: internal error: packet corrupted before sending "
	       "(built %s, now %s; report ID 0x%02x, byte sum 0x%02x); not sent",
	       drvthis->name, dump, wire, pkt[0], pkt_sum(pkt));
	return -1;
}


/**
 * Write one packet to the interrupt OUT endpoint. While connecting, retry a
 * write that timed out without sending anything: behind VM USB passthrough
 * the first command after opening the panel sometimes times out even with
 * SMC_CONNECT_WRITE_TIMEOUT.
 * \param pkt          The packet.
 * \param dump         Its hexdump, for the log.
 * \param transferred  Set to the bytes sent by the last try.
 * \param took_ms      Set to the duration of the last try.
 * \return             libusb's result of the last try.
 * Side effects: USB writes; logs each try at debug level.
 */
static int
smc_write_packet(Driver *drvthis, unsigned char *pkt, const char *dump,
		 int *transferred, long long *took_ms)
{
	PrivateData *p = drvthis->private_data;
	int ret, try, tries = p->connected ? 1 : SMC_CONNECT_WRITE_TRIES;
	long long t0;
	sigset_t sigs;

	for (try = 1; ; try++) {
		*transferred = 0;
		t0 = now_ms();
		usb_enter(p, &sigs);
		ret = libusb_interrupt_transfer(p->udh, SMC_EP_OUT, pkt, SMC_PACKET_LEN,
						transferred,
						p->connected ? SMC_WRITE_TIMEOUT : SMC_CONNECT_WRITE_TIMEOUT);
		usb_leave(p, &sigs);
		*took_ms = now_ms() - t0;
		report(RPT_DEBUG, "%s: send %s -> %s, %d bytes in %lld ms%s", drvthis->name, dump,
		       usb_err_text(ret), *transferred, *took_ms, try > 1 ? " (retry)" : "");
		if (ret != LIBUSB_ERROR_TIMEOUT || *transferred != 0 || try >= tries)
			return ret;
		report(RPT_DEBUG, "%s: write timed out while connecting (try %d of %d); retrying",
		       drvthis->name, try, tries);
	}
}


/**
 * Account for a failed write: a missing panel sets p->lost at once; other
 * failures are logged once per run of failures and set p->lost after
 * SMC_MAX_ERRORS in a row.
 * \param ret          libusb's result.
 * \param transferred  Bytes sent.
 * \param dump         The packet's hexdump, for the log.
 * Side effects: updates the error counters and p->lost; logs.
 */
static void
smc_write_failed(Driver *drvthis, int ret, int transferred, const char *dump)
{
	PrivateData *p = drvthis->private_data;

	if (ret == LIBUSB_ERROR_NO_DEVICE) {
		report(RPT_DEBUG, "%s: write: display is gone", drvthis->name);
		p->lost = 1;
		return;
	}
	/*
	 * While (re)connecting, the first failure since the panel went
	 * missing is an error and repeats on every retry are debug.
	 */
	p->n_write_errors++;
	if (p->write_errors++ == 0)
		report(p->connected ? RPT_ERR : connect_err_level(p),
		       "%s: USB write to the display failed (packet %s): "
		       "%s (ret %d, %d of %d bytes sent); further write errors are "
		       "suppressed until it recovers", drvthis->name, dump,
		       usb_err_text(ret), ret, transferred, SMC_PACKET_LEN);
	if (p->write_errors >= SMC_MAX_ERRORS) {
		report(RPT_ERR, "%s: %d USB write errors in a row; reopening the display",
		       drvthis->name, p->write_errors);
		p->lost = 1;
	}
}


/**
 * Account for a successful write: totals, slow-write tracking (only once
 * connected: the first writes after opening may be slow), and recovery after
 * failures (redraw everything).
 * \param took_ms  How long the write took.
 * Side effects: updates the counters; may invalidate the display; logs.
 */
static void
smc_write_done(Driver *drvthis, long long took_ms)
{
	PrivateData *p = drvthis->private_data;

	p->n_sent++;
	if (p->connected) {
		if (took_ms > p->slowest_ms)
			p->slowest_ms = took_ms;
		if (took_ms >= SMC_SLOW_WRITE_MS)
			smc_slow_write(drvthis, took_ms);
	}
	if (p->write_errors > 0) {
		report(RPT_NOTICE, "%s: USB writes working again after %d failure(s); redrawing",
		       drvthis->name, p->write_errors);
		p->write_errors = 0;
		invalidate_display(p);
	}
}


/**
 * Send one command packet.
 * \param group    Command group (byte 1).
 * \param arg      Sub-command or argument (byte 2).
 * \param payload  Bytes 3.. (may be NULL when len is 0).
 * \param len      Payload length, 0 to SMC_PACKET_LEN - 4.
 * \retval 0   Sent.
 * \retval -1  Not connected or USB write failed (logged once per run of
 *             failures; a missing panel or too many failures set p->lost).
 * Side effects: one USB write (retried while connecting); counters; logs.
 */
static int
smc_send(Driver *drvthis, unsigned char group, unsigned char arg,
	 const unsigned char *payload, int len)
{
	PrivateData *p = drvthis->private_data;
	unsigned char pkt[SMC_PACKET_LEN];
	char dump[SMC_DUMP_LEN];
	int ret, transferred = 0;
	long long took_ms = 0;

	if (p->udh == NULL || p->lost)
		return -1;
	if (len < 0 || len > SMC_PACKET_LEN - 4) {
		report(RPT_ERR, "%s: internal error: payload length %d out of range",
		       drvthis->name, len);
		return -1;
	}
	smc_build_packet(pkt, group, arg, payload, len);
	hexdump(pkt, dump);
	if (smc_check_packet(drvthis, pkt, dump) < 0)
		return -1;
	ret = smc_write_packet(drvthis, pkt, dump, &transferred, &took_ms);
	if (ret != LIBUSB_SUCCESS || transferred != SMC_PACKET_LEN) {
		smc_write_failed(drvthis, ret, transferred, dump);
		return -1;
	}
	smc_write_done(drvthis, took_ms);
	return 0;
}


static int
smc_instr(Driver *drvthis, unsigned char instr)
{
	return smc_send(drvthis, SMC_GRP_LCD, SMC_LCD_INSTR, &instr, 1);
}


/** Write data bytes (none may be 0) at the current DDRAM/CGRAM address. */
static int
smc_data(Driver *drvthis, const unsigned char *data, int len)
{
	int n;

	while (len > 0) {
		n = (len > SMC_DATA_MAX) ? SMC_DATA_MAX : len;
		if (smc_send(drvthis, SMC_GRP_LCD, SMC_LCD_DATA, data, n) < 0)
			return -1;
		data += n;
		len -= n;
	}
	return 0;
}


/**
 * Queue a key report for get_key(); when the queue is full, drop it (the
 * first drop is warned about, the count goes into the totals).
 * Side effects: writes the queue; counts and logs drops.
 */
static void
smc_queue_key(Driver *drvthis, const unsigned char *pkt)
{
	PrivateData *p = drvthis->private_data;

	if (p->q_count == SMC_QUEUE_LEN) {
		p->n_dropped++;
		if (p->q_dropped++ == 0)
			report(RPT_WARNING, "%s: input queue full (%d reports); dropping input "
			       "until LCDd polls the keys again", drvthis->name, SMC_QUEUE_LEN);
		return;
	}
	memcpy(p->queue[(p->q_head + p->q_count) % SMC_QUEUE_LEN], pkt, SMC_PACKET_LEN);
	p->q_count++;
}


/**
 * The keepalive reply (firmware 2.x): f = 1 means the panel was idle until
 * this keepalive, and resetting it for us cleared the screen and its custom
 * characters, so everything is sent again on the next flush.
 * \param f  The reply's flag.
 * Side effects: may mark the whole display as unknown; logs.
 */
static void
smc_keepalive_reply(Driver *drvthis, unsigned char f)
{
	PrivateData *p = drvthis->private_data;

	if (f != 1) {
		report(RPT_DEBUG, "%s: keepalive reply: panel in use", drvthis->name);
		return;
	}
	invalidate_display(p);
	report(RPT_INFO, "%s: the panel was idle (its screen was reset); redrawing everything",
	       drvthis->name);
}


/**
 * Handle one input report from the panel: store the firmware revision,
 * note a keepalive reply, queue a key report for get_key(), and log anything
 * else at debug level.
 */
static void
smc_in_report(Driver *drvthis, const unsigned char *pkt, int n)
{
	PrivateData *p = drvthis->private_data;
	char dump[SMC_DUMP_LEN];

	if (n <= 0) {
		report(RPT_DEBUG, "%s: recv zero-length input report", drvthis->name);
		return;
	}
	p->good_reads++;
	hexdump(pkt, dump);
	report(RPT_DEBUG, "%s: recv %s (%d bytes)", drvthis->name, dump, n);
	if (n < 4 || pkt[0] != SMC_REPORT_IN) {
		report(RPT_WARNING, "%s: ignoring unexpected input report %s (%d bytes)",
		       drvthis->name, dump, n);
		return;
	}
	if (pkt[1] == SMC_GRP_REVISION) {
		p->revision = (pkt[2] << 8) | pkt[3];
		p->revision_pending = 0;
		report(RPT_DEBUG, "%s: firmware revision reply %d.%d", drvthis->name,
		       pkt[2], pkt[3]);
		return;
	}
	if (pkt[1] == SMC_GRP_CONTROL && pkt[2] == SMC_CTL_KEEPALIVE) {
		smc_keepalive_reply(drvthis, pkt[3]);
		return;
	}
	/*
	 * Only key reports wait for get_key(). Anything else (development
	 * builds' log entries, for example) would otherwise
	 * take queue slots and cost key presses when the queue fills.
	 */
	if (pkt[1] != SMC_GRP_KEY) {
		report(RPT_DEBUG, "%s: input report group 0x%02x is not a key report; "
		       "not queued", drvthis->name, pkt[1]);
		return;
	}
	smc_queue_key(drvthis, pkt);
}


/**
 * (Re)submit the input transfer.
 * \retval 0   Submitted.
 * \retval -1  Failed (logged; a missing panel sets p->lost).
 */
static int
smc_in_submit(Driver *drvthis)
{
	PrivateData *p = drvthis->private_data;
	int ret;

	/* A short report leaves stale bytes behind; start from zeros. */
	memset(p->in_buf, 0, sizeof(p->in_buf));
	ret = libusb_submit_transfer(p->in_xfer);
	if (ret != LIBUSB_SUCCESS) {
		report(ret == LIBUSB_ERROR_NO_DEVICE ? RPT_DEBUG : RPT_ERR,
		       "%s: cannot start the USB input transfer: %s (ret %d)",
		       drvthis->name, usb_err_text(ret), ret);
		p->lost = 1;
		return -1;
	}
	p->in_busy = 1;
	return 0;
}


/**
 * Input transfer callback. Runs inside libusb event handling, which only
 * ever happens on LCDd's thread (smc_pump() or a synchronous write).
 */
static void LIBUSB_CALL
smc_in_done(struct libusb_transfer *xfer)
{
	Driver *drvthis = xfer->user_data;
	PrivateData *p = drvthis->private_data;

	/*
	 * smc_stop_input() gave up on this transfer (not cancelled in time) and
	 * a new one may be running: free this one, and touch nothing else.
	 */
	if (xfer != p->in_xfer) {
		report(RPT_WARNING, "%s: late callback of an abandoned input transfer (%s); "
		       "freeing it", drvthis->name, xfer_status_text(xfer->status));
		libusb_free_transfer(xfer);
		return;
	}
	p->in_busy = 0;
	switch (xfer->status) {
	case LIBUSB_TRANSFER_COMPLETED:
		if (p->read_errors > 0) {
			report(RPT_NOTICE, "%s: USB reads working again after %d failure(s)",
			       drvthis->name, p->read_errors);
			p->read_errors = 0;
		}
		smc_in_report(drvthis, xfer->buffer, xfer->actual_length);
		break;
	case LIBUSB_TRANSFER_CANCELLED:
		report(RPT_DEBUG, "%s: input transfer cancelled", drvthis->name);
		return;		/* smc_disconnect() is waiting for this */
	case LIBUSB_TRANSFER_NO_DEVICE:
		report(RPT_DEBUG, "%s: read: display is gone", drvthis->name);
		p->lost = 1;
		return;
	default:
		p->n_read_errors++;
		if (p->read_errors++ == 0)
			report(RPT_ERR, "%s: USB read from the display failed: %s; retrying "
			       "(further read errors are suppressed until it recovers)",
			       drvthis->name, xfer_status_text(xfer->status));
		if (p->read_errors >= SMC_MAX_ERRORS) {
			report(RPT_ERR, "%s: %d USB read errors in a row; reopening the display",
			       drvthis->name, p->read_errors);
			p->lost = 1;
			return;
		}
		break;
	}
	if (!p->stopping)
		smc_in_submit(drvthis);
}


/** Run libusb event handling (input callbacks) for up to \c ms ms. */
static void
smc_pump(Driver *drvthis, int ms)
{
	PrivateData *p = drvthis->private_data;
	struct timeval tv;
	sigset_t sigs;
	int ret;

	tv.tv_sec = ms / 1000;
	tv.tv_usec = (ms % 1000) * 1000;
	usb_enter(p, &sigs);
	ret = libusb_handle_events_timeout_completed(p->ctx, &tv, NULL);
	usb_leave(p, &sigs);
	if (ret != LIBUSB_SUCCESS && ret != LIBUSB_ERROR_INTERRUPTED)
		report(RPT_DEBUG, "%s: libusb event handling: %s (ret %d)",
		       drvthis->name, usb_err_text(ret), ret);
}


/**
 * Open one USB device if it is the panel.
 * \param dev   A device from libusb's list.
 * \param udh   Set to the open handle, or NULL if it could not be opened.
 * \retval 1    It is the panel (opened or not).
 * \retval 0    Some other device, or one without a readable descriptor.
 * Side effects: may open the device; records its location and release in
 * the private data; logs.
 */
static int
smc_open_if_panel(Driver *drvthis, libusb_device *dev, libusb_device_handle **udh)
{
	PrivateData *p = drvthis->private_data;
	struct libusb_device_descriptor desc;
	int bus = libusb_get_bus_number(dev);
	int addr = libusb_get_device_address(dev);
	int ret = libusb_get_device_descriptor(dev, &desc);

	if (ret != LIBUSB_SUCCESS) {
		report(RPT_DEBUG, "%s: skipping USB device %d.%d: no descriptor: %s",
		       drvthis->name, bus, addr, usb_err_text(ret));
		return 0;
	}
	if (desc.idVendor != SMC_VENDOR_ID || desc.idProduct != SMC_PRODUCT_ID)
		return 0;

	usb_location(dev, p->usb_where, sizeof(p->usb_where));
	p->usb_release = desc.bcdDevice;
	report(p->connect_errors ? RPT_DEBUG : RPT_INFO,
	       "%s: found display on %s, device release %x.%02x", drvthis->name,
	       p->usb_where, p->usb_release >> 8, p->usb_release & 0xFF);
	ret = libusb_open(dev, udh);
	if (ret != LIBUSB_SUCCESS) {
		report(connect_err_level(p), "%s: cannot open USB device %04x:%04x "
		       "(bus %d address %d): %s (ret %d); LCDd needs read/write access "
		       "to the panel's USB device node (FreeBSD: /dev/ugen%d.%d)%s",
		       drvthis->name, SMC_VENDOR_ID, SMC_PRODUCT_ID, bus, addr,
		       usb_err_text(ret), ret, bus, addr, privilege_hint());
		*udh = NULL;
	}
	return 1;
}


/**
 * Find the (first) panel on the USB buses and open it.
 * \param notfound_level  Report level for "no panel found".
 * \return                The open handle, or NULL.
 * Side effects: lists the USB devices; may open the panel; logs.
 */
static libusb_device_handle *
smc_open(Driver *drvthis, int notfound_level)
{
	PrivateData *p = drvthis->private_data;
	libusb_device **list;
	libusb_device_handle *udh = NULL;
	ssize_t count, i;
	int found = 0;

	count = libusb_get_device_list(p->ctx, &list);
	if (count < 0) {
		report(connect_err_level(p), "%s: cannot list USB devices: %s (ret %d)",
		       drvthis->name, usb_err_text((int)count), (int)count);
		return NULL;
	}
	for (i = 0; i < count && !found; i++)
		found = smc_open_if_panel(drvthis, list[i], &udh);
	libusb_free_device_list(list, 1);

	if (!found)
		report(notfound_level, "%s: no Supermicro LCD (USB %04x:%04x) found; "
		       "check that the panel's USB cable is connected%s", drvthis->name,
		       SMC_VENDOR_ID, SMC_PRODUCT_ID, privilege_hint());
	return udh;
}


/**
 * Cancel the input transfer, wait for the cancellation and free it.
 * Freeing an in-flight transfer is undefined, so one that is still pending
 * after SMC_CANCEL_WAIT_MS is left allocated (and reported).
 * Side effects: libusb calls; runs input callbacks while waiting; logs.
 */
static void
smc_stop_input(Driver *drvthis)
{
	PrivateData *p = drvthis->private_data;
	long long deadline;
	int ret;

	if (p->in_xfer == NULL)
		return;
	p->stopping = 1;
	if (p->in_busy) {
		deadline = now_ms() + SMC_CANCEL_WAIT_MS;
		ret = libusb_cancel_transfer(p->in_xfer);
		report(RPT_DEBUG, "%s: cancel input transfer: %s",
		       drvthis->name, usb_err_text(ret));
		while (p->in_busy && now_ms() < deadline)
			smc_pump(drvthis, 50);
	}
	if (p->in_busy)
		report(RPT_ERR, "%s: input transfer still pending %d ms after "
		       "cancelling it; leaving it allocated", drvthis->name,
		       SMC_CANCEL_WAIT_MS);
	else
		libusb_free_transfer(p->in_xfer);
	p->in_xfer = NULL;
	p->in_busy = 0;
}


/**
 * Release the interface, hand the panel back to the kernel HID driver and
 * close it.
 * Side effects: libusb calls; logs at debug level.
 */
static void
smc_release_panel(Driver *drvthis)
{
	PrivateData *p = drvthis->private_data;
	int ret;

	if (p->udh == NULL)
		return;
	ret = libusb_release_interface(p->udh, SMC_INTERFACE);
	report(RPT_DEBUG, "%s: release interface: %s", drvthis->name, usb_err_text(ret));
	if (p->kernel_detached) {
		ret = libusb_attach_kernel_driver(p->udh, SMC_INTERFACE);
		report(RPT_DEBUG, "%s: re-attach kernel driver: %s",
		       drvthis->name, usb_err_text(ret));
	}
	libusb_close(p->udh);
	p->udh = NULL;
}


/**
 * Stop input, release the panel and hand it back to the kernel driver.
 * Safe to call at any point, also when nothing is open.
 * Side effects: see smc_stop_input() and smc_release_panel(); resets the
 * connection state and drops queued input.
 */
static void
smc_disconnect(Driver *drvthis)
{
	PrivateData *p = drvthis->private_data;

	p->connected = 0;
	smc_stop_input(drvthis);
	smc_release_panel(drvthis);
	p->kernel_detached = 0;
	p->stopping = 0;
	p->lost = 0;
	p->held_key = -1;
	p->q_head = 0;
	p->q_count = 0;
	p->revision_pending = 0;
}


/**
 * The panel refused to be configured: reset its USB port (a fresh start of
 * its USB logic) and select the configuration once more.
 * \param level  Report level for progress (debug while reconnecting).
 * \param ret    libusb's result of the refused request.
 * \retval 0     Configured after the reset.
 * \retval -1    Still unconfigured, or it re-attached as a new device (the
 *               next reconnect attempt opens that).
 * Side effects: resets the USB device; logs.
 */
static int
smc_configure_after_reset(Driver *drvthis, int level, int ret)
{
	PrivateData *p = drvthis->private_data;

	report(level, "%s: the panel refused configuration %d: %s (ret %d); resetting its "
	       "USB port", drvthis->name, SMC_CONFIGURATION, usb_err_text(ret), ret);
	ret = libusb_reset_device(p->udh);
	report(RPT_DEBUG, "%s: reset device: %s (ret %d)", drvthis->name, usb_err_text(ret), ret);
	if (ret == LIBUSB_ERROR_NOT_FOUND) {
		report(level, "%s: the panel re-attached after the reset; connecting again",
		       drvthis->name);
		return -1;
	}
	if (ret == LIBUSB_SUCCESS) {
		ret = libusb_set_configuration(p->udh, SMC_CONFIGURATION);
		report(RPT_DEBUG, "%s: set configuration %d after the reset: %s (ret %d)",
		       drvthis->name, SMC_CONFIGURATION, usb_err_text(ret), ret);
		if (ret == LIBUSB_SUCCESS) {
			report(level, "%s: panel configured after a USB port reset", drvthis->name);
			return 0;
		}
	}
	report(connect_err_level(p), "%s: the panel stays unconfigured: %s (ret %d); with "
	       "USB passthrough to a virtual machine, re-attach the panel to the VM or "
	       "unplug and replug it (Linux: usbreset %04x:%04x)%s", drvthis->name,
	       usb_err_text(ret), ret, SMC_VENDOR_ID, SMC_PRODUCT_ID, privilege_hint());
	return -1;
}


/**
 * Make sure the panel is in its configuration, so it has an interface to
 * claim. Behind some USB passthrough setups (virtual machines) the panel can
 * refuse the host's "select configuration" request while it is being
 * attached (Linux logs "can't set config #1, error -32") and then stays
 * unconfigured. Select the configuration; if the panel refuses that too,
 * reset its USB port and try once more.
 * \retval 0   Configured, or the configuration cannot be read (claiming the
 *             interface reports any problem then).
 * \retval -1  Not configured; the caller closes the handle (it may no longer
 *             be valid after a reset).
 * Side effects: may select the configuration or reset the device; logs.
 */
static int
smc_ensure_configured(Driver *drvthis)
{
	PrivateData *p = drvthis->private_data;
	int level = p->connect_errors ? RPT_DEBUG : RPT_WARNING;
	int cfg = -1, ret;

	ret = libusb_get_configuration(p->udh, &cfg);
	report(RPT_DEBUG, "%s: active configuration: %d (%s)", drvthis->name, cfg,
	       usb_err_text(ret));
	if (ret != LIBUSB_SUCCESS || cfg == SMC_CONFIGURATION)
		return 0;

	report(level, "%s: the panel is connected but not configured (configuration %d); "
	       "selecting configuration %d", drvthis->name, cfg, SMC_CONFIGURATION);
	ret = libusb_set_configuration(p->udh, SMC_CONFIGURATION);
	report(RPT_DEBUG, "%s: set configuration %d: %s (ret %d)", drvthis->name,
	       SMC_CONFIGURATION, usb_err_text(ret), ret);
	if (ret == LIBUSB_SUCCESS)
		return 0;
	return smc_configure_after_reset(drvthis, level, ret);
}


/**
 * Detach the kernel HID driver (FreeBSD: uhid(4) or usbhid(4), Linux:
 * usbhid), which owns the interface until then. It is re-attached on
 * disconnect. A failure is a warning: claiming the interface may still work.
 * Side effects: may detach the kernel driver; sets p->kernel_detached; logs.
 */
static void
smc_detach_kernel_driver(Driver *drvthis)
{
	PrivateData *p = drvthis->private_data;
	int ret = libusb_kernel_driver_active(p->udh, SMC_INTERFACE);

	report(RPT_DEBUG, "%s: kernel driver active on interface %d: %s",
	       drvthis->name, SMC_INTERFACE,
	       ret == 1 ? "yes" : ret == 0 ? "no" : usb_err_text(ret));
	if (ret != 1)
		return;
	ret = libusb_detach_kernel_driver(p->udh, SMC_INTERFACE);
	if (ret == LIBUSB_SUCCESS) {
		p->kernel_detached = 1;
		report(RPT_DEBUG, "%s: detached kernel driver", drvthis->name);
		return;
	}
	report(RPT_WARNING, "%s: cannot detach the kernel driver from interface %d: "
	       "%s (ret %d); trying to claim the interface anyway%s",
	       drvthis->name, SMC_INTERFACE, usb_err_text(ret), ret, privilege_hint());
}


/**
 * Claim the interface and start the always-pending input transfer; key
 * reports the panel queued before that are collected and dropped.
 * \retval 0   Listening.
 * \retval -1  Failed (logged).
 * Side effects: claims the interface; allocates and submits the transfer.
 */
static int
smc_claim_and_listen(Driver *drvthis)
{
	PrivateData *p = drvthis->private_data;
	int ret = libusb_claim_interface(p->udh, SMC_INTERFACE);

	if (ret != LIBUSB_SUCCESS) {
		report(connect_err_level(p), "%s: cannot claim USB interface %d: %s (ret %d); "
		       "is another program using the display?%s", drvthis->name,
		       SMC_INTERFACE, usb_err_text(ret), ret, privilege_hint());
		return -1;
	}
	p->in_xfer = libusb_alloc_transfer(0);
	if (p->in_xfer == NULL) {
		report(RPT_ERR, "%s: cannot allocate a USB transfer", drvthis->name);
		return -1;
	}
	libusb_fill_interrupt_transfer(p->in_xfer, p->udh, SMC_EP_IN, p->in_buf,
				       SMC_PACKET_LEN, smc_in_done, drvthis, 0);
	if (smc_in_submit(drvthis) < 0)
		return -1;
	smc_pump(drvthis, 10);
	p->q_head = 0;
	p->q_count = 0;
	return 0;
}


/**
 * Put the display in a known state: entry mode, clear (before showing
 * anything), display on; then redraw everything on the next flush.
 * \retval 0   Done.
 * \retval -1  The display did not accept the commands (logged).
 * Side effects: LCD commands; resets the driver's view of the display.
 */
static int
smc_init_display(Driver *drvthis)
{
	PrivateData *p = drvthis->private_data;

	if (smc_instr(drvthis, HD_ENTRYMODE_INC) < 0
	    || smc_instr(drvthis, HD_CLEAR) < 0
	    || smc_instr(drvthis, HD_DISPLAY_ON) < 0) {
		report(connect_err_level(p), "%s: display did not accept the initialization commands",
		       drvthis->name);
		return -1;
	}
	invalidate_display(p);
	memset(p->lstframe, ' ', p->width * p->height);
	p->cursor_sent = HD_DISPLAY_ON;
	return 0;
}


/**
 * Ask for the firmware revision and wait up to SMC_REPLY_WAIT_MS for the
 * reply; without one, continue with the revision unknown (-1), which the
 * driver treats like the factory firmware.
 * \retval 0   Done (p->revision set, or -1).
 * \retval -1  The panel went away meanwhile.
 * Side effects: one USB write; runs input callbacks while waiting; logs.
 */
static int
smc_read_revision(Driver *drvthis)
{
	PrivateData *p = drvthis->private_data;
	long long deadline;

	p->revision_pending = 1;
	if (smc_send(drvthis, SMC_GRP_REVISION, 0, NULL, 0) == 0) {
		deadline = now_ms() + SMC_REPLY_WAIT_MS;
		while (p->revision_pending && !p->lost && now_ms() < deadline)
			smc_pump(drvthis, 50);
	}
	if (p->lost)
		return -1;
	if (p->revision_pending) {
		p->revision_pending = 0;
		p->revision = -1;
		report(RPT_WARNING, "%s: display did not report a firmware revision within %d ms; "
		       "continuing", drvthis->name, SMC_REPLY_WAIT_MS);
	}
	return 0;
}


/**
 * The firmware revision as text: "major.minor", or "unknown".
 * \param out   Where to write it.
 * \param size  Size of out.
 * Side effects: writes out.
 */
static void
smc_fw_text(const PrivateData *p, char *out, size_t size)
{
	if (p->revision < 0)
		snprintf(out, size, "unknown");
	else
		snprintf(out, size, "%d.%d", p->revision >> 8, p->revision & 0xFF);
}


/** True if the panel's firmware has the 2.x commands (brightness, idle, time). */
static int
smc_has_2x(const PrivateData *p)
{
	return p->revision >= SMC_REVISION_2;
}


/**
 * Send a keepalive (firmware 2.x). Its reply arrives with the input reports.
 * Side effects: one USB write; sets p->last_keepalive_ms even if it fails, so
 * a failing panel is not written to on every call.
 */
static void
smc_send_keepalive(Driver *drvthis)
{
	PrivateData *p = drvthis->private_data;

	p->last_keepalive_ms = now_ms();
	smc_send(drvthis, SMC_GRP_CONTROL, SMC_CTL_KEEPALIVE, NULL, 0);
}


/**
 * Send the local time of day for the idle clock (firmware 2.x): 0B hh mm ss.
 * Side effects: one USB write; sets p->last_time_ms; logs at debug level.
 */
static void
smc_send_time(Driver *drvthis)
{
	PrivateData *p = drvthis->private_data;
	unsigned char ms[2];
	struct tm local;
	time_t secs = time(NULL);

	p->last_time_ms = now_ms();
	if (localtime_r(&secs, &local) == NULL) {
		report(RPT_WARNING, "%s: cannot read the local time; the idle clock is not set",
		       drvthis->name);
		return;
	}
	ms[0] = (unsigned char)local.tm_min;
	ms[1] = (unsigned char)(local.tm_sec > 59 ? 59 : local.tm_sec);	/* no leap second */
	if (smc_send(drvthis, SMC_GRP_TIME, (unsigned char)local.tm_hour, ms, 2) == 0)
		report(RPT_DEBUG, "%s: idle clock set to %02d:%02d:%02d", drvthis->name,
		       local.tm_hour, ms[0], ms[1]);
}


/**
 * Take over a 2.x panel just connected: set its clock and send the first
 * keepalive (from then on it idles if LCDd goes quiet). Nothing for other
 * firmware.
 * Side effects: USB writes.
 */
static void
smc_take_over(Driver *drvthis)
{
	PrivateData *p = drvthis->private_data;

	if (!smc_has_2x(p))
		return;
	smc_send_time(drvthis);
	smc_send_keepalive(drvthis);
}


/**
 * Per-frame upkeep of a 2.x panel (from flush() and the key poll): the
 * keepalive when due, and the time of day every SMC_TIME_SYNC_MS.
 * Side effects: USB writes when due.
 */
static void
smc_tick(Driver *drvthis)
{
	PrivateData *p = drvthis->private_data;
	long long now = now_ms();

	if (!smc_has_2x(p))
		return;
	if (now - p->last_keepalive_ms >= SMC_KEEPALIVE_MS)
		smc_send_keepalive(drvthis);
	if (now - p->last_time_ms >= SMC_TIME_SYNC_MS)
		smc_send_time(drvthis);
}


/**
 * Log a completed connection: "ready" at startup, "reconnected" (with the
 * outage) afterwards. The reconnect is a warning, not a notice: the matching
 * "disconnected" is an error, and pfSense runs LCDd with ReportLevel=2
 * (warnings), where a notice would make the panel look like it never came
 * back.
 * \param first  1 at LCDd startup.
 * Side effects: updates the reconnect totals; logs.
 */
static void
smc_log_connected(Driver *drvthis, int first)
{
	PrivateData *p = drvthis->private_data;
	long long gone_ms;
	char fw[16];

	smc_fw_text(p, fw, sizeof(fw));
	if (first) {
		report(RPT_INFO, "%s: display ready on %s, device release %x.%02x, "
		       "firmware revision %s", drvthis->name, p->usb_where,
		       p->usb_release >> 8, p->usb_release & 0xFF, fw);
		return;
	}
	gone_ms = now_ms() - p->missing_since_ms;
	p->n_reconnects++;
	if (gone_ms > p->longest_outage_ms)
		p->longest_outage_ms = gone_ms;
	report(RPT_WARNING, "%s: display reconnected after %lld s on %s, firmware "
	       "revision %s", drvthis->name, gone_ms / 1000, p->usb_where, fw);
}


/**
 * Open the panel, start input, initialize the display and read the firmware
 * revision.
 * \param first  1 at LCDd startup (a missing panel is logged as an error),
 *               0 for reconnect attempts (logged at debug level).
 * \retval 0     Connected.
 * \retval -1    Not connected (everything opened so far is closed again).
 * Side effects: USB device access as above; logs.
 */
static int
smc_connect(Driver *drvthis, int first)
{
	PrivateData *p = drvthis->private_data;

	p->lost = 0;
	p->stopping = 0;
	p->write_errors = 0;
	p->read_errors = 0;

	p->udh = smc_open(drvthis, first ? RPT_ERR : RPT_DEBUG);
	if (p->udh == NULL)
		return -1;
	if (smc_ensure_configured(drvthis) < 0)
		goto fail;
	smc_detach_kernel_driver(drvthis);
	if (smc_claim_and_listen(drvthis) < 0)
		goto fail;
	if (smc_init_display(drvthis) < 0)
		goto fail;
	if (smc_read_revision(drvthis) < 0)
		goto fail;
	smc_take_over(drvthis);

	p->connected = 1;
	p->connect_errors = 0;
	p->connect_tries = 0;
	smc_log_connected(drvthis, first);
	return 0;

fail:
	smc_disconnect(drvthis);
	return -1;
}


/**
 * Make sure the panel is usable: close it if a USB call found it gone, and
 * while it is missing, look for it again every SMC_RECONNECT_MS.
 * \retval 1  Connected.
 * \retval 0  Not connected (yet).
 */
static int
smc_ready(Driver *drvthis)
{
	PrivateData *p = drvthis->private_data;
	sigset_t sigs;
	int ok;

	if (p->connected && p->lost) {
		report(RPT_ERR, "%s: display disconnected or not responding; LCDd keeps "
		       "running and will use it again as soon as it is back (checking every %d s)%s",
		       drvthis->name, SMC_RECONNECT_MS / 1000, privilege_hint());
		usb_enter(p, &sigs);
		smc_disconnect(drvthis);
		usb_leave(p, &sigs);
		p->missing_since_ms = now_ms();
		p->next_connect_ms = p->missing_since_ms + SMC_RECONNECT_MS;
		return 0;
	}
	if (p->connected)
		return 1;
	if (now_ms() < p->next_connect_ms)
		return 0;

	p->connect_tries++;
	report(RPT_DEBUG, "%s: looking for the display (attempt %lu)",
	       drvthis->name, p->connect_tries);
	usb_enter(p, &sigs);
	ok = (smc_connect(drvthis, 0) == 0);
	usb_leave(p, &sigs);
	if (ok)
		return 1;
	if (p->connect_tries % SMC_REMIND_TRIES == 0)
		report(RPT_WARNING, "%s: display still not available after %lu attempts "
		       "(%lu s); still checking%s", drvthis->name, p->connect_tries,
		       p->connect_tries * (SMC_RECONNECT_MS / 1000), privilege_hint());
	p->next_connect_ms = now_ms() + SMC_RECONNECT_MS;
	return 0;
}


/* lcd_logical_driver mandatory functions */

/**
 * Read the KeyMap_* settings: the LCDd key name for each of the panel's keys.
 * \retval 0   Read.
 * \retval -1  Out of memory (logged).
 * Side effects: allocates p->keymap[]; logs each mapping.
 */
static int
smc_read_keymap(Driver *drvthis)
{
	PrivateData *p = drvthis->private_data;
	const char *s;
	int i;

	for (i = 0; i < NUM_KEYS; i++) {
		s = drvthis->config_get_string(drvthis->name, key_defaults[i].config_key, 0,
					       key_defaults[i].default_name);
		p->keymap[i] = strdup(s);
		if (p->keymap[i] == NULL) {
			report(RPT_ERR, "%s: cannot allocate key map", drvthis->name);
			return -1;
		}
		report(RPT_INFO, "%s: %s = %s", drvthis->name, key_defaults[i].config_key, s);
	}
	return 0;
}


/**
 * Read KeyRepeatDelay and KeyRepeatInterval (0-MAX_REPEAT_MS each; a bad
 * value falls back to its default with a warning). An interval of 0 turns
 * auto-repeat off.
 * Side effects: sets p->repeat_delay and p->repeat_interval; logs.
 */
static void
smc_read_repeat(Driver *drvthis)
{
	PrivateData *p = drvthis->private_data;

	p->repeat_delay = drvthis->config_get_int(drvthis->name, "KeyRepeatDelay", 0,
						  DEFAULT_REPEAT_DELAY);
	if (p->repeat_delay < 0 || p->repeat_delay > MAX_REPEAT_MS) {
		report(RPT_WARNING, "%s: KeyRepeatDelay must be 0-%d ms; using default %d",
		       drvthis->name, MAX_REPEAT_MS, DEFAULT_REPEAT_DELAY);
		p->repeat_delay = DEFAULT_REPEAT_DELAY;
	}
	p->repeat_interval = drvthis->config_get_int(drvthis->name, "KeyRepeatInterval", 0,
						     DEFAULT_REPEAT_INTERVAL);
	if (p->repeat_interval < 0 || p->repeat_interval > MAX_REPEAT_MS) {
		report(RPT_WARNING, "%s: KeyRepeatInterval must be 0-%d ms; using default %d",
		       drvthis->name, MAX_REPEAT_MS, DEFAULT_REPEAT_INTERVAL);
		p->repeat_interval = DEFAULT_REPEAT_INTERVAL;
	}
	if (p->repeat_interval == 0)
		p->repeat_delay = 0;	/* no auto-repeat */
}


/**
 * Read one promille setting (0-MAX_BRIGHTNESS); a bad value falls back to
 * its default with a warning.
 * \param key   Config key.
 * \param dflt  Default.
 * \return      The value.
 * Side effects: logs.
 */
static int
smc_read_promille(Driver *drvthis, const char *key, int dflt)
{
	int v = drvthis->config_get_int(drvthis->name, key, 0, dflt);

	if (v < 0 || v > MAX_BRIGHTNESS) {
		report(RPT_WARNING, "%s: %s must be 0-%d; using default %d",
		       drvthis->name, key, MAX_BRIGHTNESS, dflt);
		v = dflt;
	}
	report(RPT_INFO, "%s: %s = %d", drvthis->name, key, v);
	return v;
}


/**
 * Read Brightness and OffBrightness (promille). They take effect on firmware
 * 2.x only; the factory firmware's backlight is just on or off.
 * Side effects: sets p->brightness and p->offbrightness; logs.
 */
static void
smc_read_brightness(Driver *drvthis)
{
	PrivateData *p = drvthis->private_data;

	p->brightness = smc_read_promille(drvthis, "Brightness", DEFAULT_BRIGHTNESS);
	p->offbrightness = smc_read_promille(drvthis, "OffBrightness", DEFAULT_OFFBRIGHTNESS);
}


/**
 * Read CharMap: which characters the panel's ROM has for codes 0x10-0xFF.
 * An unknown name falls back to DEFAULT_CHARMAP and lists the known ones.
 * Side effects: sets p->charmap; logs.
 */
static void
smc_read_charmap(Driver *drvthis)
{
	PrivateData *p = drvthis->private_data;
	const char *s = drvthis->config_get_string(drvthis->name, "CharMap", 0, DEFAULT_CHARMAP);
	int i;

	p->charmap = charmap_get_index(s);
	if (p->charmap < 0) {
		report(RPT_ERR, "%s: unknown CharMap \"%s\"; using %s. Available:",
		       drvthis->name, s, DEFAULT_CHARMAP);
		for (i = 0; i < (int)(sizeof(available_charmaps) / sizeof(available_charmaps[0])); i++)
			report(RPT_ERR, "%s:   %s", drvthis->name, available_charmaps[i].name);
		p->charmap = charmap_get_index(DEFAULT_CHARMAP);
	}
	report(RPT_INFO, "%s: CharMap = %s", drvthis->name, available_charmaps[p->charmap].name);
}


/**
 * Allocate the frame buffer (what LCDd draws) and the copy of what the
 * display shows, both blank.
 * \retval 0   Allocated.
 * \retval -1  Out of memory (logged).
 * Side effects: allocates p->framebuf and p->lstframe.
 */
static int
smc_alloc_frames(Driver *drvthis)
{
	PrivateData *p = drvthis->private_data;

	p->framebuf = malloc(p->width * p->height);
	p->lstframe = malloc(p->width * p->height);
	if (p->framebuf == NULL || p->lstframe == NULL) {
		report(RPT_ERR, "%s: cannot allocate framebuffer", drvthis->name);
		return -1;
	}
	memset(p->framebuf, ' ', p->width * p->height);
	invalidate_display(p);
	return 0;
}


/**
 * Start libusb and record its version.
 *
 * libusb_init() on purpose: it is the same as libusb_init_context(ctx, NULL, 0)
 * (no options are needed here) and works with every libusb 1.0, including
 * those that predate libusb_init_context().
 *
 * Linux libusb starts a hotplug monitor thread here. Threads inherit the
 * signal mask, so with the signals held off while it is created, that thread
 * never receives LCDd's SIGINT/SIGTERM/SIGHUP; otherwise the kernel may
 * deliver one there and LCDd's handler would run close() alongside a libusb
 * call on the main thread (seen: 2 of 40 shutdowns).
 * \retval 0   Started.
 * \retval -1  libusb failed (logged).
 * Side effects: creates p->ctx (and libusb's threads); logs.
 */
static int
smc_start_libusb(Driver *drvthis)
{
	PrivateData *p = drvthis->private_data;
	const struct libusb_version *ver;
	sigset_t sigs;
	int ret;

	usb_enter(p, &sigs);
	ret = libusb_init(&p->ctx);
	usb_leave(p, &sigs);
	report(RPT_DEBUG, "%s: libusb_init() returned %d", drvthis->name, ret);
	if (ret != LIBUSB_SUCCESS) {
		report(RPT_ERR, "%s: cannot initialize libusb (libusb_init): %s (ret %d)",
		       drvthis->name, usb_err_text(ret), ret);
		p->ctx = NULL;
		return -1;
	}
	ver = libusb_get_version();
	if (ver != NULL)
		snprintf(p->libusb_ver, sizeof(p->libusb_ver), "%u.%u.%u%s",
			 (unsigned)ver->major, (unsigned)ver->minor, (unsigned)ver->micro,
			 ver->rc != NULL ? ver->rc : "");
	else
		snprintf(p->libusb_ver, sizeof(p->libusb_ver), "unknown");
	report(RPT_INFO, "%s: driver version %s, libusb %s", drvthis->name,
	       SMC_DRIVER_VERSION, p->libusb_ver);
	return 0;
}


/**
 * The private data's starting values that do not come from the config.
 * Side effects: writes p.
 */
static void
smc_set_defaults(PrivateData *p)
{
	p->width = SMC_WIDTH;
	p->height = SMC_HEIGHT;
	p->ccmode = standard;
	p->cursor_type = CURSOR_OFF;
	p->held_key = -1;
	p->revision = -1;
	p->level_sent = -1;
	p->start_ms = now_ms();
	snprintf(p->usb_where, sizeof(p->usb_where), "no USB port yet");
}


/**
 * Initialize the driver. A missing panel is not an error: LCDd runs and the
 * driver starts using the panel as soon as it is connected.
 * \param drvthis  Pointer to driver structure.
 * \retval 0       Success.
 * \retval <0      Error.
 * Side effects: allocates the private data; reads the configuration; starts
 * libusb; tries to connect to the panel; logs.
 */
MODULE_EXPORT int
smclcd_init(Driver *drvthis)
{
	PrivateData *p;
	sigset_t sigs;
	int ret;

	p = (PrivateData *) calloc(1, sizeof(PrivateData));
	if (p == NULL || drvthis->store_private_ptr(drvthis, p) != 0) {
		report(RPT_ERR, "%s: cannot allocate private data", drvthis->name);
		free(p);
		return -1;
	}
	smc_set_defaults(p);
	if (smc_read_keymap(drvthis) < 0)
		goto fail;
	smc_read_repeat(drvthis);
	smc_read_charmap(drvthis);
	smc_read_brightness(drvthis);
	if (smc_alloc_frames(drvthis) < 0 || smc_start_libusb(drvthis) < 0)
		goto fail;

	usb_enter(p, &sigs);
	ret = smc_connect(drvthis, 1);
	usb_leave(p, &sigs);
	if (ret < 0) {
		report(RPT_WARNING, "%s: display not available yet; LCDd keeps running and "
		       "will start using it as soon as it is connected (checking every %d s)",
		       drvthis->name, SMC_RECONNECT_MS / 1000);
		p->missing_since_ms = now_ms();
		p->next_connect_ms = p->missing_since_ms + SMC_RECONNECT_MS;
	}
	report(RPT_DEBUG, "%s: init() done", drvthis->name);
	return 0;

fail:
	/* LCDd does not call close() after a failed init(). */
	smclcd_close(drvthis);
	return -1;
}


/**
 * Log the run's totals when LCDd exits: at info level after a trouble-free
 * run, as a warning (visible at LCDd's default ReportLevel) when anything
 * went wrong, so a flaky cable or hub shows up without debug logging.
 */
static void
smc_log_totals(Driver *drvthis)
{
	PrivateData *p = drvthis->private_data;
	char totals[320], gone[32];
	int trouble = p->n_write_errors || p->n_read_errors || p->n_reconnects
		      || p->n_slow || p->n_dropped || !p->connected || p->lost;

	smc_totals_text(p, totals, sizeof(totals));
	if (!p->connected) {
		fmt_duration(now_ms() - p->missing_since_ms, gone, sizeof(gone));
		report(RPT_WARNING, "%s: totals for this run: %s; display missing for the last %s",
		       drvthis->name, totals, gone);
	}
	else
		report(trouble ? RPT_WARNING : RPT_INFO, "%s: totals for this run: %s",
		       drvthis->name, totals);
}


/**
 * Nothing drives the panel once LCDd is gone, so leave it dark: clear it,
 * switch the pixels off and turn the backlight off.
 * Side effects: LCD and backlight commands (only while connected); logs.
 */
static void
smc_switch_off(Driver *drvthis)
{
	PrivateData *p = drvthis->private_data;

	if (!p->connected || p->lost)
		return;
	if (smc_instr(drvthis, HD_CLEAR) < 0
	    || smc_instr(drvthis, HD_DISPLAY_OFF) < 0
	    || smc_send(drvthis, SMC_GRP_BACKLIGHT, 0, NULL, 0) < 0)
		report(RPT_WARNING, "%s: could not switch the display off on exit",
		       drvthis->name);
	else
		report(RPT_DEBUG, "%s: display and backlight switched off", drvthis->name);
}


/**
 * Hand a 2.x panel back (0A 00: it shows its idle clock, dimmed).
 * Side effects: one USB write; logs.
 */
static void
smc_release(Driver *drvthis)
{
	if (smc_send(drvthis, SMC_GRP_CONTROL, SMC_CTL_RELEASE, NULL, 0) < 0)
		report(RPT_WARNING, "%s: could not hand the display back on exit", drvthis->name);
	else
		report(RPT_DEBUG, "%s: display released to its idle clock", drvthis->name);
}


/**
 * Leave the panel as LCDd exits: a 2.x panel goes back to its idle clock;
 * any other is switched off, as nothing drives it once LCDd is gone.
 * Side effects: USB writes (only while connected); logs.
 */
static void
smc_leave_panel(Driver *drvthis)
{
	PrivateData *p = drvthis->private_data;

	if (!p->connected || p->lost)
		return;
	if (smc_has_2x(p))
		smc_release(drvthis);
	else
		smc_switch_off(drvthis);
}


/**
 * Free the private data and everything it owns.
 * Side effects: frees memory; p is invalid afterwards.
 */
static void
smc_free_private(PrivateData *p)
{
	int i;

	for (i = 0; i < NUM_KEYS; i++)
		free(p->keymap[i]);
	free(p->framebuf);
	free(p->lstframe);
	free(p);
}


/**
 * Close the driver (do necessary clean-up).
 * \param drvthis  Pointer to driver structure.
 * Side effects: hands a 2.x panel back to its idle clock or switches any
 * other off, releases it, stops libusb, frees the private data; logs. Leaves everything as it is when LCDd stops in the
 * middle of a USB transfer (see below).
 */
MODULE_EXPORT void
smclcd_close(Driver *drvthis)
{
	PrivateData *p = drvthis->private_data;
	sigset_t sigs;

	if (p == NULL) {
		drvthis->store_private_ptr(drvthis, NULL);
		return;
	}
	report(RPT_DEBUG, "%s: close(): connected %d, lost %d, in libusb %d, closing %d",
	       drvthis->name, p->connected, p->lost, p->in_usb, p->closing);
	/* A second signal during close() can make LCDd call it again. */
	if (p->closing) {
		report(RPT_DEBUG, "%s: close() already in progress; ignoring this call",
		       drvthis->name);
		return;
	}
	p->closing = 1;
	/*
	 * Called from a signal handler that interrupted a libusb call (a
	 * signal usb_enter() does not hold off): libusb cannot be used or
	 * shut down safely from here, and LCDd exits right after this, so
	 * leave the panel as it is and free nothing.
	 */
	if (p->in_usb > 0) {
		report(RPT_WARNING, "%s: LCDd is stopping in the middle of a USB transfer; "
		       "leaving the display as it is", drvthis->name);
		return;
	}
	usb_enter(p, &sigs);
	smc_leave_panel(drvthis);
	if (p->ctx != NULL) {
		smc_log_totals(drvthis);
		smc_disconnect(drvthis);
		libusb_exit(p->ctx);
		p->ctx = NULL;
	}
	usb_leave(p, &sigs);
	smc_free_private(p);
	report(RPT_DEBUG, "%s: close() done", drvthis->name);
	drvthis->store_private_ptr(drvthis, NULL);
}


/* lcd_logical_driver Essential output functions */

MODULE_EXPORT int
smclcd_width(Driver *drvthis)
{
	PrivateData *p = drvthis->private_data;

	return p->width;
}


MODULE_EXPORT int
smclcd_height(Driver *drvthis)
{
	PrivateData *p = drvthis->private_data;

	return p->height;
}


MODULE_EXPORT int
smclcd_cellwidth(Driver *drvthis)
{
	return SMC_CELLWIDTH;
}


MODULE_EXPORT int
smclcd_cellheight(Driver *drvthis)
{
	return SMC_CELLHEIGHT;
}


MODULE_EXPORT void
smclcd_clear(Driver *drvthis)
{
	PrivateData *p = drvthis->private_data;

	memset(p->framebuf, ' ', p->width * p->height);
	p->ccmode = standard;
}


/**
 * Write the cells of \c want that differ from what is on the display
 * (lstframe), one span per row, and record them as shown.
 * \retval 0   Done.
 * \retval -1  A write failed; rows not written stay marked as changed.
 */
static int
smc_write_rows(Driver *drvthis, const unsigned char *want)
{
	PrivateData *p = drvthis->private_data;
	int row, first, last;

	for (row = 0; row < p->height; row++) {
		const unsigned char *w = want + row * p->width;
		unsigned char *lf = p->lstframe + row * p->width;

		for (first = 0; first < p->width && w[first] == lf[first]; first++)
			;
		if (first == p->width)
			continue;
		for (last = p->width - 1; w[last] == lf[last]; last--)
			;

		p->cursor_addr = -1;
		if (smc_instr(drvthis, HD_SET_DDRAM + row * HD_LINE2_OFFSET + first) < 0
		    || smc_data(drvthis, w + first, last - first + 1) < 0)
			return -1;
		memcpy(lf + first, w + first, last - first + 1);
	}
	return 0;
}


/** True if display code \c c shows a custom character that is about to change. */
static int
uses_dirty_cc(PrivateData *p, unsigned char c)
{
	return c < 16 && p->cc[c & 7].dirty;	/* 8-15 mirror 0-7 */
}


/**
 * Step 1's frame: the new text, except cells that are about to show a
 * redefined custom character, which keep what they show now (or go blank
 * when they show another redefined character, whose shape is about to
 * change under them).
 * \param step1  Where to build it (width * height cells).
 * Side effects: writes step1.
 */
static void
smc_step1_frame(PrivateData *p, unsigned char *step1)
{
	int i, n = p->width * p->height;

	for (i = 0; i < n; i++) {
		unsigned char want = p->framebuf[i], shown = p->lstframe[i];

		if (want == shown || !uses_dirty_cc(p, want))
			step1[i] = want;
		else if (uses_dirty_cc(p, shown))
			step1[i] = ' ';		/* old shape would change under it */
		else
			step1[i] = shown;	/* keep until the new shape is there */
	}
}


/**
 * Step 2: upload the redefined custom characters to CGRAM.
 * \retval 0   Uploaded.
 * \retval -1  A write failed; characters not sent stay marked dirty.
 * Side effects: LCD writes; clears the dirty marks of the sent characters.
 */
static int
smc_upload_ccs(Driver *drvthis)
{
	PrivateData *p = drvthis->private_data;
	unsigned char rows[SMC_CELLHEIGHT];
	int i, r;

	for (i = 0; i < NUM_CCs; i++) {
		if (!p->cc[i].dirty)
			continue;
		for (r = 0; r < SMC_CELLHEIGHT; r++)
			rows[r] = (p->cc[i].data[r] & 0x1F) | CGRAM_UNUSED_BITS;
		p->cursor_addr = -1;	/* writes move the address counter */
		if (smc_instr(drvthis, HD_SET_CGRAM | (i << 3)) < 0
		    || smc_data(drvthis, rows, SMC_CELLHEIGHT) < 0)
			return -1;
		p->cc[i].dirty = 0;
	}
	return 0;
}


/**
 * Steps 1 and 2 of smc_flush_display(), when any custom character changed.
 * \retval 0   Done (or nothing to do).
 * \retval -1  A write failed.
 * Side effects: LCD writes.
 */
static int
smc_update_ccs(Driver *drvthis)
{
	PrivateData *p = drvthis->private_data;
	unsigned char step1[SMC_WIDTH * SMC_HEIGHT];
	int i, any_dirty = 0;

	for (i = 0; i < NUM_CCs; i++)
		any_dirty |= p->cc[i].dirty;
	if (!any_dirty)
		return 0;
	smc_step1_frame(p, step1);
	if (smc_write_rows(drvthis, step1) < 0)
		return -1;
	return smc_upload_ccs(drvthis);
}


/**
 * The HD44780 display-control command for LCDd's cursor type.
 * \return  HD_DISPLAY_ON with the cursor and blink bits for the type.
 * Side effects: none.
 */
static int
smc_cursor_ctrl(const PrivateData *p)
{
	switch (p->cursor_type) {
	case CURSOR_UNDER:
		return HD_DISPLAY_ON | HD_CURSOR_ON;
	case CURSOR_BLOCK:
	case CURSOR_DEFAULT_ON:
		return HD_DISPLAY_ON | HD_CURSOR_ON | HD_BLINK_ON;
	default:
		return HD_DISPLAY_ON;
	}
}


/**
 * Move the cursor (when shown) and send the cursor type, only when changed.
 * Side effects: LCD commands; updates p->cursor_addr and p->cursor_sent.
 */
static void
smc_update_cursor(Driver *drvthis)
{
	PrivateData *p = drvthis->private_data;
	int ctrl = smc_cursor_ctrl(p);
	int addr = p->cursor_y * HD_LINE2_OFFSET + p->cursor_x;

	if (ctrl != HD_DISPLAY_ON && addr != p->cursor_addr) {
		if (smc_instr(drvthis, HD_SET_DDRAM + addr) < 0)
			return;
		p->cursor_addr = addr;
	}
	if (ctrl != p->cursor_sent && smc_instr(drvthis, ctrl) == 0)
		p->cursor_sent = ctrl;
}


/**
 * Send changed custom characters, text and cursor (see smclcd_flush).
 *
 * Redefining a custom character changes every cell showing it at once. If
 * the new definitions went out before the text, cells about to get other
 * characters would briefly show the new shapes: a flash of garbage on every
 * screen change between bars, big numbers and the heartbeat. So the update
 * runs in three steps:
 *  1. write changed cells that do not need a redefined character, and blank
 *     cells that change from one redefined character to another;
 *  2. upload the redefined characters;
 *  3. write the remaining cells (those showing redefined characters).
 * A cell that keeps the same redefined character (e.g. the heartbeat) simply
 * changes shape in step 2, which is what is meant.
 * Side effects: LCD writes; what fails stays marked as changed.
 */
static void
smc_flush_display(Driver *drvthis)
{
	PrivateData *p = drvthis->private_data;

	if (smc_update_ccs(drvthis) < 0)
		return;
	if (smc_write_rows(drvthis, p->framebuf) < 0)
		return;
	smc_update_cursor(drvthis);
}


/**
 * Send changed custom characters, changed text and the cursor to the display.
 * Anything that fails to send stays marked as changed and is retried on the
 * next flush. While the panel is missing this only looks for it.
 * \param drvthis  Pointer to driver structure.
 */
MODULE_EXPORT void
smclcd_flush(Driver *drvthis)
{
	if (!smc_ready(drvthis))
		return;
	smc_tick(drvthis);
	smc_flush_display(drvthis);
}


/**
 * Translate a character from LCDd (ISO 8859-1 or what the client sends) to
 * the panel's ROM code with the configured CharMap. Codes 0-15 are the custom
 * characters and are never translated. A result of 0 cannot be sent, so it
 * becomes 8, the controller's copy of custom character 0.
 */
static unsigned char
smc_map_char(PrivateData *p, unsigned char ch)
{
	if (ch >= 16)
		ch = available_charmaps[p->charmap].charmap[ch];
	return (ch == 0) ? 8 : ch;
}


/**
 * Print a string on the screen at position (x,y).
 * The upper-left corner is (1,1), the lower-right corner is (p->width, p->height).
 */
MODULE_EXPORT void
smclcd_string(Driver *drvthis, int x, int y, const char string[])
{
	PrivateData *p = drvthis->private_data;
	int i;

	/* Compared before any arithmetic: x and y can be anywhere in the int range. */
	if (y < 1 || y > p->height)
		return;

	for (i = 0; string[i] != '\0' && x <= p->width; i++, x++) {
		if (x >= 1)
			p->framebuf[(y - 1) * p->width + (x - 1)] =
				smc_map_char(p, (unsigned char) string[i]);
	}
}


/**
 * Print a character on the screen at position (x,y).
 * The upper-left corner is (1,1), the lower-right corner is (p->width, p->height).
 */
MODULE_EXPORT void
smclcd_chr(Driver *drvthis, int x, int y, char c)
{
	PrivateData *p = drvthis->private_data;

	/* Compared before any arithmetic: x and y can be anywhere in the int range. */
	if (x < 1 || y < 1 || x > p->width || y > p->height)
		return;

	/*
	 * Data packets cannot carry a 0 byte. Custom characters 0-7 are
	 * mirrored at 8-15 by the controller, so smc_map_char() uses that copy.
	 */
	p->framebuf[(y - 1) * p->width + (x - 1)] = smc_map_char(p, (unsigned char) c);
}


/* lcd_logical_driver User-defined character functions */

/**
 * Define a custom character. It is sent to the display on the next flush.
 * \param n    Custom character to define [0 - (NUM_CCs-1)].
 * \param dat  Array of 8 (=cellheight) bytes, one per pixel row, top to bottom,
 *             LSB = rightmost pixel.
 */
MODULE_EXPORT void
smclcd_set_char(Driver *drvthis, int n, unsigned char *dat)
{
	PrivateData *p = drvthis->private_data;
	int r;

	if (n < 0 || n >= NUM_CCs || dat == NULL)
		return;

	for (r = 0; r < SMC_CELLHEIGHT; r++) {
		unsigned char row = dat[r] & 0x1F;

		if (p->cc[n].data[r] != row) {
			p->cc[n].data[r] = row;
			p->cc[n].dirty = 1;
		}
	}
}


MODULE_EXPORT int
smclcd_get_free_chars(Driver *drvthis)
{
	return NUM_CCs;
}


/* lcd_logical_driver Extended output functions */

/**
 * Draw a vertical bar bottom-up. Uses custom characters 1-7; character 0
 * stays free for the heartbeat.
 */
MODULE_EXPORT void
smclcd_vbar(Driver *drvthis, int x, int y, int len, int promille, int options)
{
	PrivateData *p = drvthis->private_data;

	if (p->ccmode != vbar) {
		unsigned char vBar[SMC_CELLHEIGHT];
		int i;

		if (p->ccmode != standard) {
			report(RPT_WARNING, "%s: vbar: cannot combine two modes using user-defined characters",
			       drvthis->name);
			return;
		}
		p->ccmode = vbar;

		memset(vBar, 0x00, sizeof(vBar));
		for (i = 1; i < SMC_CELLHEIGHT; i++) {
			vBar[SMC_CELLHEIGHT - i] = 0x1F;
			smclcd_set_char(drvthis, i, vBar);
		}
	}

	lib_vbar_static(drvthis, x, y, len, promille, options, SMC_CELLHEIGHT, 0);
}


/**
 * Draw a horizontal bar to the right. Uses custom characters 1-5.
 */
MODULE_EXPORT void
smclcd_hbar(Driver *drvthis, int x, int y, int len, int promille, int options)
{
	PrivateData *p = drvthis->private_data;

	if (p->ccmode != hbar) {
		unsigned char hBar[SMC_CELLHEIGHT];
		int i;

		if (p->ccmode != standard) {
			report(RPT_WARNING, "%s: hbar: cannot combine two modes using user-defined characters",
			       drvthis->name);
			return;
		}
		p->ccmode = hbar;

		for (i = 1; i <= SMC_CELLWIDTH; i++) {
			memset(hBar, 0x1F & ~((1 << (SMC_CELLWIDTH - i)) - 1), sizeof(hBar));
			smclcd_set_char(drvthis, i, hBar);
		}
	}

	lib_hbar_static(drvthis, x, y, len, promille, options, SMC_CELLWIDTH, 0);
}


/**
 * Put a ROM character code straight into the frame buffer (no CharMap).
 * \param x, y  Position (1-based); outside the display nothing happens.
 * \param code  ROM code.
 * Side effects: writes the frame buffer.
 */
static void
smc_put_rom(PrivateData *p, int x, int y, unsigned char code)
{
	if (x >= 1 && y >= 1 && x <= p->width && y <= p->height)
		p->framebuf[(y - 1) * p->width + (x - 1)] = code;
}


/*
 * Big numbers: the idle clock's font (firmware 2.x, bigfont.c), so LCDd's big
 * digits and the idle clock look the same: seven-segment digits 3 cells wide
 * with 2-pixel strokes, built from all 8 custom characters. Custom character
 * 0 is the heartbeat's in every other mode; while big digits are shown the
 * heartbeat is not drawn (smclcd_icon()). Custom characters work on every
 * firmware, so this is the font on factory panels too.
 */
#define SMC_BIGNUM_GLYPHS 8

/**
 * Load the big-number font into custom characters 0-7.
 * Side effects: marks those characters for upload on the next flush.
 */
static void
smc_bignum_load(Driver *drvthis)
{
	static unsigned char glyphs[SMC_BIGNUM_GLYPHS][SMC_CELLHEIGHT] = {
		/* 0: left stroke (segments f, e) */
		{ b_____XX, b_____XX, b_____XX, b_____XX, b_____XX, b_____XX, b_____XX, b_____XX },
		/* 1: right stroke (b, c) */
		{ b__XX___, b__XX___, b__XX___, b__XX___, b__XX___, b__XX___, b__XX___, b__XX___ },
		/* 2: top bar (a) */
		{ b__XXXXX, b__XXXXX, b_______, b_______, b_______, b_______, b_______, b_______ },
		/* 3: top bar and the upper half of the middle bar (a, g) */
		{ b__XXXXX, b__XXXXX, b_______, b_______, b_______, b_______, b_______, b__XXXXX },
		/* 4: upper half of the middle bar (g) */
		{ b_______, b_______, b_______, b_______, b_______, b_______, b_______, b__XXXXX },
		/* 5: bottom bar (d) */
		{ b_______, b_______, b_______, b_______, b_______, b_______, b__XXXXX, b__XXXXX },
		/* 6: lower half of the middle bar and the bottom bar (g, d) */
		{ b__XXXXX, b_______, b_______, b_______, b_______, b_______, b__XXXXX, b__XXXXX },
		/* 7: lower half of the middle bar (g) */
		{ b__XXXXX, b_______, b_______, b_______, b_______, b_______, b_______, b_______ },
	};
	int i;

	for (i = 0; i < SMC_BIGNUM_GLYPHS; i++)
		smclcd_set_char(drvthis, i, glyphs[i]);
}


/* Big digits: [digit][line][column]; 0-7 is a custom character, else a ROM code. */
static const char smc_bignum_map[10][2][3] = {
	{ { 0, 2, 1 },     { 0, 5, 1 } },	/* 0 */
	{ { ' ', ' ', 1 }, { ' ', ' ', 1 } },	/* 1 */
	{ { ' ', 3, 1 },   { 0, 6, ' ' } },	/* 2 */
	{ { ' ', 3, 1 },   { ' ', 6, 1 } },	/* 3 */
	{ { 0, 4, 1 },     { ' ', 7, 1 } },	/* 4 */
	{ { 0, 3, ' ' },   { ' ', 6, 1 } },	/* 5 */
	{ { 0, 3, ' ' },   { 0, 6, 1 } },	/* 6 */
	{ { ' ', 2, 1 },   { ' ', ' ', 1 } },	/* 7 */
	{ { 0, 3, 1 },     { 0, 6, 1 } },	/* 8 */
	{ { 0, 3, 1 },     { ' ', 6, 1 } },	/* 9 */
};


/**
 * The colon's ROM code: the middle dot of the A00 ROM (0xA5), as the idle
 * clock uses; a period through the CharMap for other ROMs.
 * Side effects: none.
 */
static unsigned char
smc_colon_code(PrivateData *p)
{
	const char *map = available_charmaps[p->charmap].name;

	if (strcmp(map, "hd44780_default") == 0 || strcmp(map, "none") == 0)
		return 0xA5;
	return smc_map_char(p, '.');
}


/**
 * Draw one big digit (3 columns) or the colon (1 column) on both lines.
 * \param x    Left column (1-based).
 * \param num  0-9, or 10 for the colon.
 * Side effects: writes the frame buffer.
 */
static void
smc_bignum_draw(Driver *drvthis, int x, int num)
{
	PrivateData *p = drvthis->private_data;
	int y, dx;

	if (num == 10) {
		smc_put_rom(p, x, 1, smc_colon_code(p));
		smc_put_rom(p, x, 2, smc_colon_code(p));
		return;
	}
	for (y = 0; y < 2; y++)
		for (dx = 0; dx < 3; dx++)
			smclcd_chr(drvthis, x + dx, y + 1, smc_bignum_map[num][y][dx]);
}


/**
 * Write a big number to the screen.
 * \param num  Character to write (0 - 10 with 10 representing ':')
 * Side effects: may load the font (switching to big-number mode); writes the
 * frame buffer; logs a warning when another mode holds the custom characters.
 */
MODULE_EXPORT void
smclcd_num(Driver *drvthis, int x, int num)
{
	PrivateData *p = drvthis->private_data;

	if (num < 0 || num > 10)
		return;
	/*
	 * LCDd checks only x > 0 for big numbers; a digit is 3 columns wide, so
	 * any x from -1 to width shows part of it. Outside that, x + 2 could
	 * overflow: draw nothing.
	 */
	if (x < -1 || x > p->width) {
		report(RPT_DEBUG, "%s: num: column %d is off the display; not drawn",
		       drvthis->name, x);
		return;
	}
	if (p->ccmode != bignum) {
		if (p->ccmode != standard) {
			report(RPT_WARNING, "%s: num: cannot combine two modes using user-defined characters",
			       drvthis->name);
			return;
		}
		p->ccmode = bignum;
		smc_bignum_load(drvthis);
	}
	smc_bignum_draw(drvthis, x, num);
}


/* Icon shapes (custom characters), rows top to bottom. */
static unsigned char smc_heart_open[SMC_CELLHEIGHT] =
	{ b_______, b___X_X_, b__X_X_X, b__X___X, b__X___X, b___X_X_, b____X__, b_______ };
static unsigned char smc_heart_filled[SMC_CELLHEIGHT] =
	{ b_______, b___X_X_, b__XXXXX, b__XXXXX, b__XXXXX, b___XXX_, b____X__, b_______ };
static unsigned char smc_arrow_up[SMC_CELLHEIGHT] =
	{ b____X__, b___XXX_, b__X_X_X, b____X__, b____X__, b____X__, b____X__, b_______ };
static unsigned char smc_arrow_down[SMC_CELLHEIGHT] =
	{ b____X__, b____X__, b____X__, b____X__, b__X_X_X, b___XXX_, b____X__, b_______ };
static unsigned char smc_checkbox_off[SMC_CELLHEIGHT] =
	{ b_______, b_______, b__XXXXX, b__X___X, b__X___X, b__X___X, b__XXXXX, b_______ };
static unsigned char smc_checkbox_on[SMC_CELLHEIGHT] =
	{ b____X__, b____X__, b__XXX_X, b__X_XX_, b__X_X_X, b__X___X, b__XXXXX, b_______ };
static unsigned char smc_checkbox_gray[SMC_CELLHEIGHT] =
	{ b_______, b_______, b__XXXXX, b__X_X_X, b__XX_XX, b__X_X_X, b__XXXXX, b_______ };

/* Icons drawn with custom characters 1-5 in "icons" mode; 0 stays the heartbeat's. */
static const struct {
	int icon;
	int cc;
	unsigned char *shape;
} smc_cc_icons[] = {
	{ ICON_ARROW_UP,      1, smc_arrow_up },
	{ ICON_ARROW_DOWN,    2, smc_arrow_down },
	{ ICON_CHECKBOX_OFF,  3, smc_checkbox_off },
	{ ICON_CHECKBOX_ON,   4, smc_checkbox_on },
	{ ICON_CHECKBOX_GRAY, 5, smc_checkbox_gray },
};


/**
 * The ROM's own arrow, through the CharMap: by LCDproc convention 0x1B and
 * 0x1A are the left and right arrows, and each map points them at the right
 * ROM codes (0x7F/0x7E on the A00 ROM this panel has). CharMap "none" passes
 * 0x1A/0x1B through, which is blank on that ROM: use its arrow codes instead.
 * (A map that keeps 0x1A/0x1B, like hd44780_euro, does so because that ROM
 * has its arrows there.)
 * \param right  1 for the right arrow, 0 for the left.
 * \return       The ROM code.
 * Side effects: none.
 */
static unsigned char
smc_arrow_code(const PrivateData *p, int right)
{
	if (strcmp(available_charmaps[p->charmap].name, "none") == 0)
		return right ? 0x7E : 0x7F;
	return available_charmaps[p->charmap].charmap[right ? 0x1A : 0x1B];
}


/**
 * Draw an icon that needs one of custom characters 1-5 (arrows up/down,
 * checkboxes). Bars and big numbers use those characters too; then the
 * server core draws a replacement.
 * \retval 0   Drawn.
 * \retval -1  Not one of these icons, or another mode holds the characters.
 * Side effects: may switch to "icons" mode; redefines a custom character;
 * writes the frame buffer.
 */
static int
smc_icon_custom(Driver *drvthis, int x, int y, int icon)
{
	PrivateData *p = drvthis->private_data;
	size_t i;

	for (i = 0; i < sizeof(smc_cc_icons) / sizeof(smc_cc_icons[0]); i++) {
		if (smc_cc_icons[i].icon != icon)
			continue;
		if (p->ccmode != icons && p->ccmode != standard) {
			report(RPT_DEBUG, "%s: icon 0x%x: custom characters are in use by another "
			       "mode; leaving it to the server core", drvthis->name, icon);
			return -1;
		}
		p->ccmode = icons;
		smclcd_set_char(drvthis, smc_cc_icons[i].cc, smc_cc_icons[i].shape);
		smclcd_chr(drvthis, x, y, (char)smc_cc_icons[i].cc);
		return 0;
	}
	return -1;	/* ellipsis, player symbols: the server core draws those */
}


/**
 * Place an icon on the screen.
 * \retval 0   Icon has been written.
 * \retval -1  Server core shall draw a replacement.
 * Side effects: writes the frame buffer; may redefine custom characters.
 */
MODULE_EXPORT int
smclcd_icon(Driver *drvthis, int x, int y, int icon)
{
	PrivateData *p = drvthis->private_data;

	switch (icon) {
	case ICON_BLOCK_FILLED:
		/* ROM code 0xFF (full block), not subject to CharMap; works in every mode. */
		smc_put_rom(p, x, y, 0xFF);
		return 0;
	case ICON_HEART_OPEN:
		if (p->ccmode == bignum)
			return 0;	/* the font uses character 0: no heartbeat over big digits */
		smclcd_set_char(drvthis, 0, smc_heart_open);
		smclcd_chr(drvthis, x, y, 0);
		return 0;
	case ICON_HEART_FILLED:
		if (p->ccmode == bignum)
			return 0;
		smclcd_set_char(drvthis, 0, smc_heart_filled);
		smclcd_chr(drvthis, x, y, 0);
		return 0;
	case ICON_ARROW_LEFT:
	case ICON_SELECTOR_AT_RIGHT:	/* a selector right of the item points left */
		smc_put_rom(p, x, y, smc_arrow_code(p, 0));
		return 0;
	case ICON_ARROW_RIGHT:
	case ICON_SELECTOR_AT_LEFT:	/* a selector left of the item points right */
		smc_put_rom(p, x, y, smc_arrow_code(p, 1));
		return 0;
	}
	return smc_icon_custom(drvthis, x, y, icon);
}


/**
 * Set the cursor position and type. Applied on the next flush.
 */
MODULE_EXPORT void
smclcd_cursor(Driver *drvthis, int x, int y, int type)
{
	PrivateData *p = drvthis->private_data;

	/* Compared before any arithmetic: x and y can be anywhere in the int range. */
	if (x < 1 || y < 1 || x > p->width || y > p->height)
		type = CURSOR_OFF;
	else {
		p->cursor_x = x - 1;
		p->cursor_y = y - 1;
	}
	p->cursor_type = type;
}


/**
 * The panel's backlight level for a promille brightness, on the owner's
 * curve: 1.3 levels per percent up to 20 % (level 26), then straight to 255
 * at 100 %; 10 % = 13, 80 % = 198. The low end is stretched because the eye
 * sees small duty cycles as brighter than they are.
 * \param promille  0-1000 (clamped).
 * \return          0 (dark) to 255 (full).
 * Side effects: none.
 */
static int
smc_brightness_level(int promille)
{
	if (promille <= 0)
		return 0;
	if (promille >= MAX_BRIGHTNESS)
		return 255;
	if (promille <= 200)
		return (promille * 13 + 50) / 100;
	return 26 + ((promille - 200) * 229 + 400) / 800;
}


/**
 * Send a backlight level (firmware 2.x).
 * Side effects: one USB write; records the level; logs at debug level.
 */
static void
smc_send_level(Driver *drvthis, int level)
{
	PrivateData *p = drvthis->private_data;

	if (smc_send(drvthis, SMC_GRP_BRIGHTNESS, (unsigned char)level, NULL, 0) == 0) {
		p->level_sent = level;
		report(RPT_DEBUG, "%s: backlight level %d", drvthis->name, level);
	}
}


/**
 * Turn the backlight on or off. On firmware 2.x "on" is at Brightness and
 * "off" at OffBrightness (dark when that is 0); the factory firmware only
 * switches. LCDd calls this on every frame, so only changes are sent.
 * Side effects: USB writes when something changed; logs at debug level.
 */
MODULE_EXPORT void
smclcd_backlight(Driver *drvthis, int on)
{
	PrivateData *p = drvthis->private_data;
	int level = (on == BACKLIGHT_ON) ? 255 : 0;
	unsigned char state;

	if (smc_has_2x(p))
		level = smc_brightness_level(on == BACKLIGHT_ON ? p->brightness : p->offbrightness);
	state = (level > 0) ? 1 : 0;
	if (!smc_ready(drvthis))
		return;
	if (smc_has_2x(p) && state && level != p->level_sent)
		smc_send_level(drvthis, level);
	if (p->backlight == state)
		return;
	if (smc_send(drvthis, SMC_GRP_BACKLIGHT, state, NULL, 0) == 0) {
		p->backlight = state;
		report(RPT_DEBUG, "%s: backlight %s", drvthis->name, state ? "on" : "off");
	}
}


/**
 * The brightness LCDd set for a backlight state.
 * \param state  BACKLIGHT_ON or BACKLIGHT_OFF.
 * \return       Promille.
 * Side effects: none.
 */
MODULE_EXPORT int
smclcd_get_brightness(Driver *drvthis, int state)
{
	PrivateData *p = drvthis->private_data;

	return (state == BACKLIGHT_ON) ? p->brightness : p->offbrightness;
}


/**
 * Set the brightness for a backlight state (LCDd's menu or a client). It is
 * applied by the next backlight() call; it changes nothing on the factory
 * firmware.
 * \param state     BACKLIGHT_ON or BACKLIGHT_OFF.
 * \param promille  0-1000 (clamped).
 * Side effects: sets the stored brightness.
 */
MODULE_EXPORT void
smclcd_set_brightness(Driver *drvthis, int state, int promille)
{
	PrivateData *p = drvthis->private_data;

	if (promille < 0)
		promille = 0;
	if (promille > MAX_BRIGHTNESS)
		promille = MAX_BRIGHTNESS;
	if (state == BACKLIGHT_ON)
		p->brightness = promille;
	else
		p->offbrightness = promille;
}


/**
 * Take key reports from the queue until a new press: releases end the
 * auto-repeat of their key, every press report is a new press (the panel
 * sends one per press). Stops after a press, so the next one is returned on
 * the next call.
 * \return  The pressed key's number, or -1 if the queue had none.
 * Side effects: consumes queued reports; sets the held key and its repeat
 * times; logs at debug level, unknown key numbers as warnings.
 */
static int
smc_next_press(Driver *drvthis)
{
	PrivateData *p = drvthis->private_data;
	const unsigned char *pkt;
	int k;

	while (p->q_count > 0) {
		pkt = p->queue[p->q_head];
		k = pkt[2];
		p->q_head = (p->q_head + 1) % SMC_QUEUE_LEN;
		p->q_count--;
		if (pkt[1] != SMC_GRP_KEY) {
			report(RPT_DEBUG, "%s: ignoring input report group %d", drvthis->name, pkt[1]);
			continue;
		}
		if (k >= NUM_KEYS) {
			report(RPT_WARNING, "%s: unknown key number %d (event %d)",
			       drvthis->name, k, pkt[3]);
			continue;
		}
		if (!pkt[3]) {
			report(RPT_DEBUG, "%s: key %d (%s) released", drvthis->name, k, p->keymap[k]);
			if (k == p->held_key)
				p->held_key = -1;
			continue;
		}
		report(RPT_DEBUG, "%s: key %d (%s) pressed", drvthis->name, k, p->keymap[k]);
		p->held_key = k;
		p->held_since_ms = now_ms();
		p->next_repeat_ms = p->held_since_ms + p->repeat_delay;
		return k;
	}
	return -1;
}


/**
 * Auto-repeat the held key after KeyRepeatDelay, every KeyRepeatInterval ms.
 * If no release arrives within SMC_MAX_HOLD_MS the repeat stops, so a lost
 * release report cannot repeat a key forever.
 * \return  The key to repeat now, or -1.
 * Side effects: advances the repeat time or forgets the held key; logs a
 * warning when it gives up on a key.
 */
static int
smc_repeat_key(Driver *drvthis)
{
	PrivateData *p = drvthis->private_data;
	long long now = now_ms();

	if (p->held_key < 0)
		return -1;
	if (now - p->held_since_ms > SMC_MAX_HOLD_MS) {
		report(RPT_WARNING, "%s: key %d (%s) held for over %d s without a release "
		       "report; stopping its auto-repeat", drvthis->name, p->held_key,
		       p->keymap[p->held_key], SMC_MAX_HOLD_MS / 1000);
		p->held_key = -1;
		return -1;
	}
	if (p->repeat_delay <= 0 || now < p->next_repeat_ms)
		return -1;
	p->next_repeat_ms = now + p->repeat_interval;
	return p->held_key;
}


/* lcd_logical_driver Essential input functions */

/**
 * Get key from the panel without blocking.
 * The panel sends one report when a key is pressed and one when it is
 * released; see smc_next_press() and smc_repeat_key().
 * \return  LCDd key name, or NULL if no key.
 * Side effects: runs USB input callbacks; consumes queued key reports; may
 * reconnect a missing panel; logs.
 */
MODULE_EXPORT const char *
smclcd_get_key(Driver *drvthis)
{
	PrivateData *p = drvthis->private_data;
	int key;

	if (!smc_ready(drvthis))
		return NULL;
	smc_pump(drvthis, 0);		/* collect reports that have arrived */
	if (!smc_ready(drvthis))
		return NULL;
	smc_tick(drvthis);

	key = smc_next_press(drvthis);
	if (p->q_count == 0 && p->q_dropped > 0) {
		report(RPT_WARNING, "%s: %lu input report(s) were dropped while the queue was full",
		       drvthis->name, p->q_dropped);
		p->q_dropped = 0;
	}
	if (key < 0)
		key = smc_repeat_key(drvthis);
	return (key < 0) ? NULL : p->keymap[key];
}


/**
 * Provide some information about this driver: what it is, where the panel
 * is and the run's totals. Clients get this with LCDd's "info" command.
 */
MODULE_EXPORT const char *
smclcd_get_info(Driver *drvthis)
{
	PrivateData *p = drvthis->private_data;
	char totals[320], fw[16];

	smc_totals_text(p, totals, sizeof(totals));
	if (!p->connected)
		snprintf(p->info, sizeof(p->info),
			 "Supermicro USB LCD %04x:%04x, %dx%d, driver %s, libusb %s; "
			 "not connected; %s", SMC_VENDOR_ID, SMC_PRODUCT_ID, p->width,
			 p->height, SMC_DRIVER_VERSION, p->libusb_ver, totals);
	else {
		smc_fw_text(p, fw, sizeof(fw));
		snprintf(p->info, sizeof(p->info),
			 "Supermicro USB LCD %04x:%04x, %dx%d, driver %s, libusb %s; "
			 "on %s, device release %x.%02x, firmware revision %s; %s",
			 SMC_VENDOR_ID, SMC_PRODUCT_ID, p->width, p->height,
			 SMC_DRIVER_VERSION, p->libusb_ver, p->usb_where,
			 p->usb_release >> 8, p->usb_release & 0xFF, fw, totals);
	}
	return p->info;
}
