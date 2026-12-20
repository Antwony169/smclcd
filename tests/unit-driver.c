/*
 * unit-driver: CMocka unit tests for the LCDd driver.
 *
 * The driver source is compiled into this program (DRIVER_C names it), with
 * libusb's transfer functions replaced by stubs that record every packet the
 * driver sends, and LCDd's report() replaced by one that records the
 * messages. Each test starts from a connected panel with the input transfer
 * pending, as tests/fuzz-driver.c does, and plays the panel by handing input
 * reports to the driver's transfer callback.
 *
 * Build and run it in a configured LCDproc tree: the README's "Testing" section
 * shows how (tests/run-unit-tests.sh does the same on a build host).
 */

/*-
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Copyright (c) 2026 Tony Bowers <tony@bowerssystems.net>
 */

#include <limits.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <libusb.h>

#include <cmocka.h>

#define MAX_SENT 256
#define MAX_REPORTS 256
#define REPORT_TEXT 256

/* ---- libusb stubs (declared before the driver so its calls bind to them) ---- */

static unsigned char g_sent[MAX_SENT][16];
static int g_sent_count;

static int g_submits;				/* libusb_submit_transfer() calls */
static struct libusb_transfer *g_freed;	/* the last transfer freed */

int stub_submit(struct libusb_transfer *t) { (void)t; g_submits++; return 0; }
int stub_cancel(struct libusb_transfer *t) { (void)t; return 0; }
void stub_free(struct libusb_transfer *t) { g_freed = t; }
int stub_events(libusb_context *c, struct timeval *tv, int *done)
{ (void)c; (void)tv; (void)done; return 0; }
int stub_release(libusb_device_handle *h, int i) { (void)h; (void)i; return 0; }
int stub_attach(libusb_device_handle *h, int i) { (void)h; (void)i; return 0; }
void stub_close(libusb_device_handle *h) { (void)h; }
ssize_t stub_list(libusb_context *c, libusb_device ***l) { (void)c; *l = NULL; return 0; }
void stub_free_list(libusb_device **l, int u) { (void)l; (void)u; }

/* Every packet the driver writes is recorded. */
int stub_xfer(libusb_device_handle *h, unsigned char ep, unsigned char *d, int len, int *n,
	      unsigned int to)
{
	(void)h; (void)ep; (void)to;
	if (g_sent_count < MAX_SENT && len == 16)
		memcpy(g_sent[g_sent_count++], d, 16);
	*n = len;
	return 0;
}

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

#ifndef DRIVER_C
# define DRIVER_C "smclcd.c"
#endif
#include DRIVER_C

/* ---- LCDd's report(): every message is recorded ---- */

static char g_reports[MAX_REPORTS][REPORT_TEXT];
static int g_report_levels[MAX_REPORTS];
static int g_report_count;

void report(const int level, const char *format, ...)
{
	va_list args;

	if (g_report_count >= MAX_REPORTS)
		return;
	va_start(args, format);
	vsnprintf(g_reports[g_report_count], REPORT_TEXT, format, args);
	va_end(args);
	g_report_levels[g_report_count++] = level;
}

/* Whether a message at @level or more severe (lower number) contains @text. */
static int reported(int level, const char *text)
{
	int i;

	for (i = 0; i < g_report_count; i++)
		if (g_report_levels[i] <= level && strstr(g_reports[i], text) != NULL)
			return 1;
	return 0;
}

/* ---- a connected panel ---- */

static Driver g_drv;
static struct libusb_transfer g_xfer;

static int store(Driver *d, void *p) { d->private_data = p; return 0; }

/* CMocka group setup: a connected driver with default settings. */
static int connected_panel(void **state)
{
	PrivateData *p = calloc(1, sizeof(*p));
	int i;

	(void)state;
	if (p == NULL)
		return -1;
	memset(&g_drv, 0, sizeof(g_drv));
	g_drv.name = "unit";
	g_drv.store_private_ptr = store;
	g_drv.private_data = p;
	p->width = SMC_WIDTH;
	p->height = SMC_HEIGHT;
	p->framebuf = malloc(SMC_WIDTH * SMC_HEIGHT);
	p->lstframe = malloc(SMC_WIDTH * SMC_HEIGHT);
	if (p->framebuf == NULL || p->lstframe == NULL)
		return -1;
	memset(p->framebuf, ' ', SMC_WIDTH * SMC_HEIGHT);
	memset(p->lstframe, ' ', SMC_WIDTH * SMC_HEIGHT);
	for (i = 0; i < NUM_KEYS; i++)
		p->keymap[i] = (char *)key_defaults[i].default_name;
	p->ccmode = standard;
	p->held_key = -1;
	p->revision = -1;
	p->start_ms = now_ms();
	p->repeat_delay = DEFAULT_REPEAT_DELAY;
	p->repeat_interval = DEFAULT_REPEAT_INTERVAL;
	p->backlight = -1;
	p->cursor_sent = HD_DISPLAY_ON;
	p->cursor_addr = -1;
	p->udh = (libusb_device_handle *)&g_drv;
	p->ctx = (libusb_context *)&g_drv;
	memset(&g_xfer, 0, sizeof(g_xfer));
	g_xfer.user_data = &g_drv;
	g_xfer.buffer = p->in_buf;
	g_xfer.length = SMC_PACKET_LEN;
	p->in_xfer = &g_xfer;
	p->in_busy = 1;
	p->connected = 1;
	p->revision = 0x0102;	/* the factory firmware unless a test says otherwise */
	p->brightness = 1000;
	p->offbrightness = 0;
	p->level_sent = -1;
	p->last_keepalive_ms = now_ms();
	p->last_time_ms = now_ms();
	/* Everything LCDd wires up; LCDproc's bar and big-number helpers call back through these. */
	g_drv.width = smclcd_width;
	g_drv.height = smclcd_height;
	g_drv.cellwidth = smclcd_cellwidth;
	g_drv.cellheight = smclcd_cellheight;
	g_drv.chr = smclcd_chr;
	g_drv.string = smclcd_string;
	g_drv.icon = smclcd_icon;
	g_drv.clear = smclcd_clear;
	g_drv.flush = smclcd_flush;
	g_drv.set_char = smclcd_set_char;
	g_drv.get_free_chars = smclcd_get_free_chars;
	g_drv.vbar = smclcd_vbar;
	g_drv.hbar = smclcd_hbar;
	g_drv.num = smclcd_num;
	g_drv.cursor = smclcd_cursor;
	g_drv.backlight = smclcd_backlight;
	g_drv.get_key = smclcd_get_key;
	g_drv.set_brightness = smclcd_set_brightness;
	g_drv.get_brightness = smclcd_get_brightness;
	g_sent_count = 0;
	g_report_count = 0;
	return 0;
}

static int release_panel(void **state)
{
	PrivateData *p = g_drv.private_data;

	(void)state;
	free(p->framebuf);
	free(p->lstframe);
	free(p);
	g_drv.private_data = NULL;
	return 0;
}

/* The panel sends one input report: aa @group @b2 @b3, zero padded. */
static void panel_sends(unsigned char group, unsigned char b2, unsigned char b3)
{
	PrivateData *p = g_drv.private_data;

	memset(p->in_buf, 0, sizeof(p->in_buf));
	p->in_buf[0] = SMC_REPORT_IN;
	p->in_buf[1] = group;
	p->in_buf[2] = b2;
	p->in_buf[3] = b3;
	g_xfer.status = LIBUSB_TRANSFER_COMPLETED;
	g_xfer.actual_length = SMC_PACKET_LEN;
	smc_in_done(&g_xfer);
}

/* ---- tests ---- */

/* The next key get_key() returns: a NULL is a test failure, not a crash. */
static void expect_key(const char *name)
{
	const char *key = smclcd_get_key(&g_drv);

	assert_non_null(key);
	assert_string_equal(key, name);
}

static void key_press_is_returned_by_its_name(void **state)
{
	(void)state;
	panel_sends(SMC_GRP_KEY, 4, 1);	/* key 4 (Enter) pressed */
	expect_key("Enter");
}

static void revision_reply_is_stored(void **state)
{
	PrivateData *p = g_drv.private_data;

	(void)state;
	panel_sends(SMC_GRP_REVISION, 1, 2);
	assert_int_equal(p->revision, 0x0102);
	assert_null(smclcd_get_key(&g_drv));
}

/*
 * Firmware 2.x sends keepalive replies (group 0A) and, in development
 * builds, log entries (group 7E). They must not take key-queue slots: a
 * burst of them must not cost a key press.
 */
static void non_key_reports_do_not_crowd_out_keys(void **state)
{
	int i;

	(void)state;
	for (i = 0; i < SMC_QUEUE_LEN; i++)
		panel_sends(i % 2 ? 0x0A : 0x7E, 1, 0);
	panel_sends(SMC_GRP_KEY, 1, 1);	/* key 1 (Right) pressed */
	expect_key("Right");
	assert_false(reported(RPT_WARNING, "dropping"));
}

/* Groups of the packets sent so far, as a bit set (bit = group number, 0-63). */
static unsigned long long sent_groups(void)
{
	unsigned long long groups = 0;
	int i;

	for (i = 0; i < g_sent_count; i++) {
		assert_int_equal(g_sent[i][0], SMC_REPORT_OUT);
		assert_true(g_sent[i][1] < 64);
		groups |= 1ULL << g_sent[i][1];
	}
	return groups;
}

/* Everything LCDd does in a typical session's frames. */
static void draw_typical_frames(void)
{
	static unsigned char custom[SMC_CELLWIDTH * SMC_CELLHEIGHT];
	int frame;

	PrivateData *p = g_drv.private_data;

	for (frame = 0; frame < 3; frame++) {
		p->last_keepalive_ms = now_ms() - SMC_KEEPALIVE_MS;	/* a keepalive is due */
		p->last_time_ms = now_ms() - SMC_TIME_SYNC_MS;		/* and a clock sync */
		smclcd_set_brightness(&g_drv, BACKLIGHT_ON, 300 + 300 * frame);
		smclcd_set_brightness(&g_drv, BACKLIGHT_OFF, 200);
		smclcd_clear(&g_drv);
		smclcd_string(&g_drv, 1, 1, "Hello panel");
		smclcd_chr(&g_drv, 16, 2, 'x');
		smclcd_vbar(&g_drv, 1, 2, 2, 500, 0);
		smclcd_hbar(&g_drv, 2, 2, 5, 700, 0);
		smclcd_icon(&g_drv, 15, 1, frame % 2 ? ICON_HEART_OPEN : ICON_HEART_FILLED);
		smclcd_cursor(&g_drv, 3, 1, frame % 2 ? CURSOR_BLOCK : CURSOR_OFF);
		smclcd_backlight(&g_drv, frame % 2 ? BACKLIGHT_OFF : BACKLIGHT_ON);
		smclcd_flush(&g_drv);
		smclcd_clear(&g_drv);
		smclcd_num(&g_drv, 1, frame);
		smclcd_num(&g_drv, 5, 10);	/* the colon */
		smclcd_set_char(&g_drv, 3, custom);
		smclcd_flush(&g_drv);
		smclcd_get_key(&g_drv);
	}
	smc_take_over(&g_drv);
	smc_leave_panel(&g_drv);
}

/*
 * Backwards compatibility: the factory firmware (revision 1.2) only ever
 * gets LCD commands (02) and the backlight (07) while LCDd draws.
 */
static void factory_firmware_gets_only_factory_commands(void **state)
{
	unsigned long long allowed = (1ULL << SMC_GRP_LCD) | (1ULL << SMC_GRP_BACKLIGHT);

	(void)state;
	draw_typical_frames();
	assert_true(g_sent_count > 0);
	assert_int_equal(sent_groups() & ~allowed, 0);
}

/* A firmware that never answered the revision request is treated as factory. */
static void unknown_revision_gets_only_factory_commands(void **state)
{
	PrivateData *p = g_drv.private_data;
	unsigned long long allowed = (1ULL << SMC_GRP_LCD) | (1ULL << SMC_GRP_BACKLIGHT);

	(void)state;
	p->revision = -1;
	draw_typical_frames();
	assert_int_equal(sent_groups() & ~allowed, 0);
}

static void held_key_repeats_after_the_delay(void **state)
{
	PrivateData *p = g_drv.private_data;

	(void)state;
	panel_sends(SMC_GRP_KEY, 0, 1);	/* Up pressed */
	expect_key("Up");
	assert_null(smclcd_get_key(&g_drv));	/* not yet */
	p->next_repeat_ms = now_ms() - 1;	/* the repeat delay has passed */
	expect_key("Up");
	panel_sends(SMC_GRP_KEY, 0, 0);	/* released */
	p->next_repeat_ms = now_ms() - 1;
	assert_null(smclcd_get_key(&g_drv));
}

static void lost_release_stops_the_repeat(void **state)
{
	PrivateData *p = g_drv.private_data;

	(void)state;
	panel_sends(SMC_GRP_KEY, 3, 1);	/* Down pressed, release never arrives */
	expect_key("Down");
	p->held_since_ms = now_ms() - SMC_MAX_HOLD_MS - 1;
	p->next_repeat_ms = now_ms() - 1;
	assert_null(smclcd_get_key(&g_drv));
	assert_true(reported(RPT_WARNING, "without a release"));
	assert_int_equal(p->held_key, -1);
}

static void unknown_key_number_is_ignored(void **state)
{
	(void)state;
	panel_sends(SMC_GRP_KEY, NUM_KEYS, 1);
	assert_null(smclcd_get_key(&g_drv));
	assert_true(reported(RPT_WARNING, "unknown key number"));
}

static void short_or_foreign_reports_are_ignored(void **state)
{
	PrivateData *p = g_drv.private_data;

	(void)state;
	memset(p->in_buf, 0, sizeof(p->in_buf));
	p->in_buf[0] = 0x55;	/* not the panel's report ID */
	p->in_buf[1] = SMC_GRP_KEY;
	p->in_buf[3] = 1;
	g_xfer.status = LIBUSB_TRANSFER_COMPLETED;
	g_xfer.actual_length = SMC_PACKET_LEN;
	smc_in_done(&g_xfer);
	g_xfer.actual_length = 3;	/* too short */
	p->in_buf[0] = SMC_REPORT_IN;
	smc_in_done(&g_xfer);
	assert_null(smclcd_get_key(&g_drv));
}

/* ---- firmware 2.x ---- */

/* How many packets of @group (and @sub, unless -1) were sent. */
static int count_sent(int group, int sub)
{
	int i, n = 0;

	for (i = 0; i < g_sent_count; i++)
		if (g_sent[i][1] == group && (sub < 0 || g_sent[i][2] == sub))
			n++;
	return n;
}

/* The last packet of @group sent, or NULL. */
static const unsigned char *last_sent(int group)
{
	int i;

	for (i = g_sent_count - 1; i >= 0; i--)
		if (g_sent[i][1] == group)
			return g_sent[i];
	return NULL;
}

static void as_firmware_2(void)
{
	PrivateData *p = g_drv.private_data;

	p->revision = 0x0200;
}

/* The owner's curve: 10 % = 13, 20 % = 26, 80 % = 198, 100 % = 255. */
static void brightness_follows_the_curve(void **state)
{
	(void)state;
	assert_int_equal(smc_brightness_level(0), 0);
	assert_int_equal(smc_brightness_level(100), 13);
	assert_int_equal(smc_brightness_level(200), 26);
	assert_int_equal(smc_brightness_level(800), 198);
	assert_int_equal(smc_brightness_level(1000), 255);
	assert_int_equal(smc_brightness_level(-5), 0);
	assert_int_equal(smc_brightness_level(2000), 255);
}

static void backlight_on_sends_the_level_on_firmware_2(void **state)
{
	const unsigned char *b;

	(void)state;
	as_firmware_2();
	smclcd_set_brightness(&g_drv, BACKLIGHT_ON, 800);
	smclcd_backlight(&g_drv, BACKLIGHT_ON);
	b = last_sent(SMC_GRP_BRIGHTNESS);
	assert_non_null(b);
	assert_int_equal(b[2], 198);
	assert_int_equal(last_sent(SMC_GRP_BACKLIGHT)[2], 1);
	smclcd_backlight(&g_drv, BACKLIGHT_ON);		/* no change: nothing more */
	assert_int_equal(count_sent(SMC_GRP_BRIGHTNESS, -1), 1);
	assert_int_equal(smclcd_get_brightness(&g_drv, BACKLIGHT_ON), 800);
}

/* LCDd's backlight "off" dims to OffBrightness when that is above 0. */
static void backlight_off_dims_to_offbrightness(void **state)
{
	(void)state;
	as_firmware_2();
	smclcd_set_brightness(&g_drv, BACKLIGHT_OFF, 200);
	smclcd_backlight(&g_drv, BACKLIGHT_OFF);
	assert_int_equal(last_sent(SMC_GRP_BRIGHTNESS)[2], 26);
	assert_int_equal(last_sent(SMC_GRP_BACKLIGHT)[2], 1);
}

static void backlight_off_is_dark_without_offbrightness(void **state)
{
	(void)state;
	as_firmware_2();
	smclcd_backlight(&g_drv, BACKLIGHT_OFF);
	assert_int_equal(last_sent(SMC_GRP_BACKLIGHT)[2], 0);
	assert_int_equal(count_sent(SMC_GRP_BRIGHTNESS, -1), 0);
}

/* A keepalive every SMC_KEEPALIVE_MS, from flush() or the key poll. */
static void keepalive_is_sent_when_due(void **state)
{
	PrivateData *p = g_drv.private_data;

	(void)state;
	as_firmware_2();
	smclcd_flush(&g_drv);
	assert_int_equal(count_sent(SMC_GRP_CONTROL, SMC_CTL_KEEPALIVE), 0);
	p->last_keepalive_ms = now_ms() - SMC_KEEPALIVE_MS;
	smclcd_flush(&g_drv);
	assert_int_equal(count_sent(SMC_GRP_CONTROL, SMC_CTL_KEEPALIVE), 1);
	smclcd_get_key(&g_drv);
	assert_int_equal(count_sent(SMC_GRP_CONTROL, SMC_CTL_KEEPALIVE), 1);
	p->last_keepalive_ms = now_ms() - SMC_KEEPALIVE_MS;
	smclcd_get_key(&g_drv);
	assert_int_equal(count_sent(SMC_GRP_CONTROL, SMC_CTL_KEEPALIVE), 2);
}

/* The keepalive reply says the panel was idle: its screen was reset, so redraw all. */
static void idle_panel_is_redrawn(void **state)
{
	int before;

	(void)state;
	as_firmware_2();
	smclcd_string(&g_drv, 1, 1, "Hello");
	smclcd_backlight(&g_drv, BACKLIGHT_ON);
	smclcd_flush(&g_drv);
	before = g_sent_count;
	smclcd_flush(&g_drv);
	assert_int_equal(g_sent_count, before);		/* nothing changed */
	panel_sends(SMC_GRP_CONTROL, SMC_CTL_KEEPALIVE, 1);
	smclcd_backlight(&g_drv, BACKLIGHT_ON);
	smclcd_flush(&g_drv);
	assert_true(count_sent(SMC_GRP_LCD, SMC_LCD_DATA) >= 2);	/* the text again */
	assert_int_equal(count_sent(SMC_GRP_BACKLIGHT, -1), 2);
	assert_true(reported(RPT_INFO, "was idle"));
}

/* A keepalive reply without the idle flag changes nothing. */
static void busy_panel_is_not_redrawn(void **state)
{
	int before;

	(void)state;
	as_firmware_2();
	smclcd_string(&g_drv, 1, 1, "Hello");
	smclcd_flush(&g_drv);
	before = g_sent_count;
	panel_sends(SMC_GRP_CONTROL, SMC_CTL_KEEPALIVE, 0);
	smclcd_flush(&g_drv);
	assert_int_equal(g_sent_count, before);
}

static void clock_is_set_every_minute(void **state)
{
	PrivateData *p = g_drv.private_data;
	const unsigned char *t;
	struct tm now;
	time_t secs;

	(void)state;
	as_firmware_2();
	smclcd_flush(&g_drv);
	assert_int_equal(count_sent(SMC_GRP_TIME, -1), 0);
	p->last_time_ms = now_ms() - SMC_TIME_SYNC_MS;
	secs = time(NULL);
	smclcd_flush(&g_drv);
	localtime_r(&secs, &now);
	t = last_sent(SMC_GRP_TIME);
	assert_non_null(t);
	assert_int_equal(t[2], now.tm_hour);
	assert_true(t[3] == now.tm_min || t[3] == (now.tm_min + 1) % 60);
	assert_true(t[4] < 60);
}

/* Taking over a 2.x panel: the clock and a first keepalive. */
static void take_over_sets_the_clock_and_takes_control(void **state)
{
	(void)state;
	as_firmware_2();
	smc_take_over(&g_drv);
	assert_int_equal(count_sent(SMC_GRP_TIME, -1), 1);
	assert_int_equal(count_sent(SMC_GRP_CONTROL, SMC_CTL_KEEPALIVE), 1);
}

/* Closing hands a 2.x panel back (idle clock) instead of switching it off. */
static void closing_releases_a_2x_panel(void **state)
{
	(void)state;
	as_firmware_2();
	smc_leave_panel(&g_drv);
	assert_int_equal(count_sent(SMC_GRP_CONTROL, SMC_CTL_RELEASE), 1);
	assert_int_equal(count_sent(SMC_GRP_BACKLIGHT, -1), 0);
}

/* The factory firmware is still switched off: display off, backlight off. */
static void closing_switches_a_factory_panel_off(void **state)
{
	(void)state;
	smc_leave_panel(&g_drv);
	assert_int_equal(last_sent(SMC_GRP_BACKLIGHT)[2], 0);
	assert_int_equal(count_sent(SMC_GRP_CONTROL, -1), 0);
}

/* Big digits use the idle clock's font: all 8 custom characters. */
static void big_digits_use_the_idle_clock_font(void **state)
{
	PrivateData *p = g_drv.private_data;
	int i;

	(void)state;
	smclcd_num(&g_drv, 1, 8);
	for (i = 0; i < SMC_CELLHEIGHT; i++) {
		assert_int_equal(p->cc[0].data[i], 0x03);	/* left stroke */
		assert_int_equal(p->cc[1].data[i], 0x18);	/* right stroke */
	}
	assert_int_equal(p->cc[3].data[0], 0x1F);		/* top + middle */
	assert_int_equal(p->cc[3].data[7], 0x1F);
	/* the 8: left stroke (custom 0, sent as its copy 8), top + middle, right stroke */
	assert_int_equal(p->framebuf[0], 8);
	assert_int_equal(p->framebuf[1], 3);
	assert_int_equal(p->framebuf[2], 1);
	smclcd_num(&g_drv, 4, 10);				/* the colon: ROM middle dots */
	assert_int_equal(p->framebuf[3], 0xA5);
	assert_int_equal(p->framebuf[SMC_WIDTH + 3], 0xA5);
}

/* While big digits are shown the heart is not drawn: it would overwrite a digit shape. */
static void heart_is_not_drawn_over_big_digits(void **state)
{
	PrivateData *p = g_drv.private_data;

	(void)state;
	smclcd_num(&g_drv, 1, 8);
	smclcd_icon(&g_drv, 16, 1, ICON_HEART_FILLED);
	assert_int_equal(p->cc[0].data[0], 0x03);
	assert_int_equal(p->framebuf[15], ' ');
	smclcd_clear(&g_drv);					/* another screen: the heart is back */
	smclcd_icon(&g_drv, 16, 1, ICON_HEART_FILLED);
	assert_int_equal(p->framebuf[15], 8);
}

/*
 * Positions at the ends of the int range (a client's num widget at x = INT_MAX
 * reaches smclcd_num() unclipped) change nothing and do not overflow: the
 * unit tests run with UBSan, which stops on a signed overflow.
 */
static void extreme_positions_change_nothing(void **state)
{
	PrivateData *p = g_drv.private_data;
	unsigned char before[SMC_WIDTH * SMC_HEIGHT];

	(void)state;
	memcpy(before, p->framebuf, sizeof(before));
	smclcd_num(&g_drv, INT_MAX, 8);
	smclcd_num(&g_drv, INT_MIN, 8);
	smclcd_chr(&g_drv, INT_MIN, 1, 'A');
	smclcd_chr(&g_drv, 1, INT_MIN, 'A');
	smclcd_string(&g_drv, INT_MIN, 1, "AB");
	smclcd_string(&g_drv, 1, INT_MIN, "AB");
	smclcd_cursor(&g_drv, INT_MIN, INT_MIN, CURSOR_BLOCK);
	assert_memory_equal(before, p->framebuf, sizeof(before));
	assert_int_equal(p->cursor_type, CURSOR_OFF);
	smclcd_num(&g_drv, 15, 8);			/* partly visible: columns 15-16 */
	assert_int_equal(p->framebuf[14], 8);
	smclcd_string(&g_drv, -1, 1, "ABC");		/* starts off-screen: only the C */
	assert_int_equal(p->framebuf[0], 'C');
}

/*
 * A late callback from an input transfer that was given up on (not cancelled
 * within SMC_CANCEL_WAIT_MS) is freed and ignored: not processed as input, and
 * the driver's current transfer is not submitted a second time.
 */
static void abandoned_transfer_callback_is_ignored(void **state)
{
	PrivateData *p = g_drv.private_data;
	struct libusb_transfer stale = g_xfer;
	unsigned char buf[SMC_PACKET_LEN] = { SMC_REPORT_IN, SMC_GRP_KEY, 0, 1 };

	(void)state;
	stale.buffer = buf;
	stale.status = LIBUSB_TRANSFER_COMPLETED;
	stale.actual_length = SMC_PACKET_LEN;
	g_submits = 0;
	g_freed = NULL;
	smc_in_done(&stale);
	assert_int_equal(p->q_count, 0);
	assert_int_equal(g_submits, 0);
	assert_ptr_equal(g_freed, &stale);
	assert_true(reported(RPT_WARNING, "abandoned input transfer"));
}

int main(void)
{
	const struct CMUnitTest tests[] = {
		cmocka_unit_test_setup_teardown(key_press_is_returned_by_its_name,
						connected_panel, release_panel),
		cmocka_unit_test_setup_teardown(revision_reply_is_stored,
						connected_panel, release_panel),
		cmocka_unit_test_setup_teardown(non_key_reports_do_not_crowd_out_keys,
						connected_panel, release_panel),
		cmocka_unit_test_setup_teardown(factory_firmware_gets_only_factory_commands,
						connected_panel, release_panel),
		cmocka_unit_test_setup_teardown(unknown_revision_gets_only_factory_commands,
						connected_panel, release_panel),
		cmocka_unit_test_setup_teardown(held_key_repeats_after_the_delay,
						connected_panel, release_panel),
		cmocka_unit_test_setup_teardown(lost_release_stops_the_repeat,
						connected_panel, release_panel),
		cmocka_unit_test_setup_teardown(unknown_key_number_is_ignored,
						connected_panel, release_panel),
		cmocka_unit_test_setup_teardown(short_or_foreign_reports_are_ignored,
						connected_panel, release_panel),
		cmocka_unit_test(brightness_follows_the_curve),
		cmocka_unit_test_setup_teardown(backlight_on_sends_the_level_on_firmware_2,
						connected_panel, release_panel),
		cmocka_unit_test_setup_teardown(backlight_off_dims_to_offbrightness,
						connected_panel, release_panel),
		cmocka_unit_test_setup_teardown(backlight_off_is_dark_without_offbrightness,
						connected_panel, release_panel),
		cmocka_unit_test_setup_teardown(keepalive_is_sent_when_due,
						connected_panel, release_panel),
		cmocka_unit_test_setup_teardown(idle_panel_is_redrawn,
						connected_panel, release_panel),
		cmocka_unit_test_setup_teardown(busy_panel_is_not_redrawn,
						connected_panel, release_panel),
		cmocka_unit_test_setup_teardown(clock_is_set_every_minute,
						connected_panel, release_panel),
		cmocka_unit_test_setup_teardown(take_over_sets_the_clock_and_takes_control,
						connected_panel, release_panel),
		cmocka_unit_test_setup_teardown(closing_releases_a_2x_panel,
						connected_panel, release_panel),
		cmocka_unit_test_setup_teardown(closing_switches_a_factory_panel_off,
						connected_panel, release_panel),
		cmocka_unit_test_setup_teardown(big_digits_use_the_idle_clock_font,
						connected_panel, release_panel),
		cmocka_unit_test_setup_teardown(heart_is_not_drawn_over_big_digits,
						connected_panel, release_panel),
		cmocka_unit_test_setup_teardown(extreme_positions_change_nothing,
						connected_panel, release_panel),
		cmocka_unit_test_setup_teardown(abandoned_transfer_callback_is_ignored,
						connected_panel, release_panel),
	};

	return cmocka_run_group_tests(tests, NULL, NULL);
}
