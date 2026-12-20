/*
 * fuzz-driver: libFuzzer harness for the smclcd driver.
 *
 * The driver source is compiled in with libusb's transfer functions replaced
 * by stubs, so the fuzzer plays both the panel (input reports of any length
 * and content, every transfer status including "device gone") and LCDd
 * (key polls, text and characters at any position, custom characters,
 * flushes, cursor, icons, backlight, bars, big numbers). After every event
 * the driver's invariants are checked; any violation, crash or sanitizer
 * report is a finding.
 *
 * Build it with clang in a configured LCDproc tree: the README's "Testing"
 * section shows how (tests/run-fuzz.sh does the same on a build host).
 *
 * Input format: a sequence of events, each one opcode byte followed by its
 * operands (missing bytes read as 0).
 */

/*-
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (c) 2026 Tony Bowers <tony@bowerssystems.net>
 */

#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <libusb.h>

/* ---- libusb stubs (declared before the driver so its calls bind to them) ---- */
static int stub_cancel_pending;
static int stub_submit_fail;
int stub_submit(struct libusb_transfer *t) { (void)t; return stub_submit_fail ? LIBUSB_ERROR_NO_DEVICE : 0; }
int stub_cancel(struct libusb_transfer *t) { (void)t; stub_cancel_pending = 1; return 0; }
void stub_free(struct libusb_transfer *t) { (void)t; }
int stub_events(libusb_context *c, struct timeval *tv, int *done);
int stub_xfer(libusb_device_handle *h, unsigned char ep, unsigned char *d, int len, int *n, unsigned int to)
{ (void)h; (void)ep; (void)d; (void)to; *n = len; return 0; }
int stub_release(libusb_device_handle *h, int i) { (void)h; (void)i; return 0; }
int stub_attach(libusb_device_handle *h, int i) { (void)h; (void)i; return 0; }
void stub_close(libusb_device_handle *h) { (void)h; }
/* A reconnect attempt (only after 2 s of a missing panel) finds no devices. */
ssize_t stub_list(libusb_context *c, libusb_device ***l) { (void)c; *l = NULL; return 0; }
void stub_free_list(libusb_device **l, int u) { (void)l; (void)u; }
#define libusb_get_device_list stub_list
#define libusb_free_device_list stub_free_list
#define libusb_submit_transfer stub_submit
#define libusb_cancel_transfer stub_cancel
#define libusb_free_transfer stub_free
#define libusb_handle_events_timeout_completed stub_events
#define libusb_interrupt_transfer stub_xfer
#define libusb_release_interface stub_release
#define libusb_attach_kernel_driver stub_attach
#define libusb_close stub_close

#ifndef SMCLCD_C
# define SMCLCD_C "smclcd.c"
#endif
#include SMCLCD_C

/* LCDd's report() (the driver logs a lot; the fuzzer needs none of it) */
void report(const int level, const char *format, ...) { (void)level; (void)format; }

static Driver drv;
static struct libusb_transfer xfer;

/* Deliver the cancellation the driver asked for, as libusb would on its next event loop. */
int stub_events(libusb_context *c, struct timeval *tv, int *done)
{
	(void)c; (void)tv; (void)done;
	if (stub_cancel_pending && drv.private_data != NULL) {
		stub_cancel_pending = 0;
		xfer.status = LIBUSB_TRANSFER_CANCELLED;
		xfer.actual_length = 0;
		smc_in_done(&xfer);
	}
	return 0;
}

static int store(Driver *d, void *p) { d->private_data = p; return 0; }

static const uint8_t *in;
static size_t left;
static unsigned get8(void) { if (left == 0) return 0; left--; return *in++; }

static void
check_invariants(PrivateData *p, const char *key)
{
	int i, ok = (key == NULL);
	sigset_t now;

	/* Every driver call must leave libusb and restore the signal mask. */
	if (p->in_usb != 0) { fprintf(stderr, "in_usb is %d after a driver call\n", p->in_usb); abort(); }
	sigprocmask(SIG_SETMASK, NULL, &now);
	if (sigismember(&now, SIGTERM) || sigismember(&now, SIGINT) || sigismember(&now, SIGHUP)) {
		fprintf(stderr, "SIGTERM/SIGINT/SIGHUP left blocked after a driver call\n"); abort();
	}
	for (i = 0; i < NUM_KEYS; i++)
		ok |= (key == p->keymap[i]);
	if (!ok) { fprintf(stderr, "get_key returned a pointer that is not a key name\n"); abort(); }
	if (p->q_count < 0 || p->q_count > SMC_QUEUE_LEN || p->q_head < 0 || p->q_head >= SMC_QUEUE_LEN) {
		fprintf(stderr, "queue out of bounds: head %d count %d\n", p->q_head, p->q_count); abort();
	}
	if (p->held_key < -1 || p->held_key >= NUM_KEYS) { fprintf(stderr, "held_key %d\n", p->held_key); abort(); }
	if (p->charmap < 0) { fprintf(stderr, "charmap %d\n", p->charmap); abort(); }
	if (p->cursor_x < 0 || p->cursor_x >= p->width || p->cursor_y < 0 || p->cursor_y >= p->height) {
		fprintf(stderr, "cursor %d,%d\n", p->cursor_x, p->cursor_y); abort();
	}
}

static PrivateData *
setup(void)
{
	PrivateData *p = calloc(1, sizeof(*p));
	int i, nmaps = (int)(sizeof(available_charmaps) / sizeof(available_charmaps[0]));

	if (p == NULL)
		abort();
	memset(&drv, 0, sizeof(drv));
	drv.name = "smclcd";
	drv.store_private_ptr = store;
	drv.private_data = p;
	drv.width = smclcd_width;
	drv.height = smclcd_height;
	drv.cellwidth = smclcd_cellwidth;
	drv.cellheight = smclcd_cellheight;
	/* Everything LCDd would wire up; LCDproc's lib_*bar/adv_bignum call back through these. */
	drv.chr = smclcd_chr;
	drv.string = smclcd_string;
	drv.icon = smclcd_icon;
	drv.clear = smclcd_clear;
	drv.flush = smclcd_flush;
	drv.set_char = smclcd_set_char;
	drv.get_free_chars = smclcd_get_free_chars;
	drv.vbar = smclcd_vbar;
	drv.hbar = smclcd_hbar;
	drv.num = smclcd_num;
	drv.cursor = smclcd_cursor;
	drv.backlight = smclcd_backlight;
	drv.get_key = smclcd_get_key;
	drv.get_info = smclcd_get_info;
	p->width = SMC_WIDTH;
	p->height = SMC_HEIGHT;
	p->framebuf = malloc(SMC_WIDTH * SMC_HEIGHT);
	p->lstframe = malloc(SMC_WIDTH * SMC_HEIGHT);
	if (p->framebuf == NULL || p->lstframe == NULL)
		abort();
	memset(p->framebuf, ' ', SMC_WIDTH * SMC_HEIGHT);
	memset(p->lstframe, ' ', SMC_WIDTH * SMC_HEIGHT);
	for (i = 0; i < NUM_KEYS; i++)
		p->keymap[i] = (char *)key_defaults[i].default_name;
	p->charmap = (int)(get8() % nmaps);
	p->ccmode = standard;
	p->held_key = -1;
	p->revision = -1;
	p->start_ms = now_ms();
	snprintf(p->usb_where, sizeof(p->usb_where), "USB bus 1 port 2 (address 3, full speed)");
	p->repeat_delay = DEFAULT_REPEAT_DELAY;
	p->repeat_interval = DEFAULT_REPEAT_INTERVAL;
	p->backlight = -1;
	p->cursor_sent = HD_DISPLAY_ON;
	p->cursor_addr = -1;
	/* connected, with the input transfer pending */
	p->udh = (libusb_device_handle *)&drv;
	p->ctx = (libusb_context *)&drv;
	memset(&xfer, 0, sizeof(xfer));
	xfer.user_data = &drv;
	xfer.buffer = p->in_buf;
	xfer.length = SMC_PACKET_LEN;
	p->in_xfer = &xfer;
	p->in_busy = 1;
	p->connected = 1;
	stub_cancel_pending = 0;
	stub_submit_fail = 0;
	return p;
}

int
LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	PrivateData *p;
	const char *key = NULL;
	unsigned char buf[64];
	int i, n, x, y;

	in = data;
	left = size;
	p = setup();
	while (left > 0) {
		unsigned op = get8() % 15;

		key = NULL;
		switch (op) {
		case 0:		/* a completed input transfer, any length (beyond libusb's limit too) */
		case 1:
			if (p->in_xfer == NULL || !p->in_busy)
				break;
			for (i = 0; i < SMC_PACKET_LEN; i++)
				p->in_buf[i] = (unsigned char)get8();
			if (op == 1) {	/* make it look like a real report more often */
				p->in_buf[0] = SMC_REPORT_IN;
				p->in_buf[1] = (get8() & 1) ? SMC_GRP_KEY : SMC_GRP_REVISION;
			}
			xfer.status = LIBUSB_TRANSFER_COMPLETED;
			xfer.actual_length = (int)(get8() % 40) - 4;	/* -4 .. 35 */
			if (xfer.actual_length < 0)
				xfer.actual_length = 0;
			smc_in_done(&xfer);
			break;
		case 2:		/* a failed input transfer (every libusb status) */
			if (p->in_xfer == NULL || !p->in_busy)
				break;
			xfer.status = (enum libusb_transfer_status)(get8() % 7);
			xfer.actual_length = 0;
			stub_submit_fail = (get8() % 8 == 0);
			smc_in_done(&xfer);
			stub_submit_fail = 0;
			break;
		case 3:
			key = smclcd_get_key(&drv);
			break;
		case 4:		/* string at any position, any bytes */
			x = (int)(signed char)get8();
			y = (int)(signed char)get8();
			n = (int)(get8() % (sizeof(buf) - 1));
			for (i = 0; i < n; i++)
				buf[i] = (unsigned char)get8();
			buf[n] = '\0';
			smclcd_string(&drv, x, y, (const char *)buf);
			break;
		case 5:
			x = (int)(signed char)get8();
			y = (int)(signed char)get8();
			smclcd_chr(&drv, x, y, (char)get8());
			break;
		case 6:
			n = (int)(signed char)get8();
			for (i = 0; i < 8; i++)
				buf[i] = (unsigned char)get8();
			smclcd_set_char(&drv, n, buf);
			break;
		case 7:
			smclcd_flush(&drv);
			break;
		case 8:
			x = (int)(signed char)get8();
			y = (int)(signed char)get8();
			smclcd_cursor(&drv, x, y, (int)(get8() % 6));
			break;
		case 9:
			x = (int)(signed char)get8();
			y = (int)(signed char)get8();
			smclcd_icon(&drv, x, y, (int)get8() | ((int)get8() << 8));
			break;
		case 10:
			smclcd_backlight(&drv, (int)(get8() & 1));
			break;
		case 11:	/* bars: promille may be out of range in real clients too */
			x = (int)(get8() % 20) - 2;
			y = (int)(get8() % 5) - 1;
			n = (int)(get8() % 20);
			if (get8() & 1)
				smclcd_hbar(&drv, x, y, n, (int)get8() * 5, 0);
			else
				smclcd_vbar(&drv, x, y, n, (int)get8() * 5, 0);
			break;
		case 12:
			smclcd_num(&drv, (int)(get8() % 20) - 2, (int)(get8() % 14) - 2);
			break;
		case 13:
			smclcd_clear(&drv);
			break;
		case 14:	/* diagnostics: counters near their limits, slow writes, info text */
			if (get8() & 1) {
				p->n_sent = (unsigned long)-1 - get8();
				p->n_reconnects = (unsigned long)-1;
				p->longest_outage_ms = (long long)get8() << 40;
				p->slowest_ms = (long long)get8() << 50;
				p->usb_release = 0xFFFF;
			}
			smc_slow_write(&drv, (long long)get8() * 4);
			if (strlen(smclcd_get_info(&drv)) >= sizeof(p->info))
				abort();
			if (get8() % 8 == 0)
				smc_log_totals(&drv);
			break;
		}
		check_invariants(p, key);
	}

	/* tear down as close() would, without the USB parts */
	if (p->in_xfer != NULL)
		smc_disconnect(&drv);
	free(p->framebuf);
	free(p->lstframe);
	free(p);
	drv.private_data = NULL;
	return 0;
}
