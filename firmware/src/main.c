/*
 * main.c - Firmware for the Supermicro USB LCD panel (FP-LCD-M1, AT89C5131A).
 *
 * Speaks the panel's existing protocol (proto.c; PROTOCOL.md in the driver
 * repo) over a USB HID interface (usb.c), drives the LCD (lcd.c) and reports
 * the six keys (keys.c); while no driver controls it, it shows a big clock
 * (idle.c). One main loop does all the work; the only interrupts are the
 * 1 ms tick (tick.c) and the backlight's PWM edges (backlight.c).
 * Production builds run with the watchdog (about 1 s), serviced here and
 * nowhere else.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "backlight.h"
#include "board.h"
#include "clock.h"
#include "config.h"
#include "control.h"
#include "idle.h"
#include "keys.h"
#include "lcd.h"
#include "log.h"
#include "proto.h"
#include "reports.h"
#include "tick.h"
#include "usb.h"

static FW_XDATA keys_state_t g_keys; /* ERAM: internal RAM is scarce */

static void main_loop_once(void);
static void show_control_change(uint8_t change);
static void sample_keys(void);
static void queue_key_events(void);
static void send_pending(void);

/**
 * main() - Initialize the panel, then run the main loop forever.
 *
 * Side effects: everything the firmware does; never returns.
 */
void main(void)
{
    reports_init();
    proto_init();
    clock_init();
    keys_init(&g_keys);
    tick_init();
    backlight_init();
    board_init();
    usb_init(); /* first, so the host finds a controller when it resets us */
    idle_enter();
    LOG_EVENT(LOG_STARTED, FW_MAJOR, FW_MINOR);
    board_watchdog_start();
    for (;;)
    {
        main_loop_once();
    }
}

/**
 * main_loop_once() - One pass: watchdog, USB, commands, keys, replies.
 *
 * Side effects: services the watchdog; USB transfers; carries out commands.
 */
static void main_loop_once(void)
{
    static FW_XDATA uint8_t packet_in[USB_PACKET];

    board_watchdog_service();
    usb_poll();
    if (usb_receive(packet_in))
    {
        show_control_change(proto_command(packet_in, tick_ms()));
    }
    show_control_change(proto_check_host(usb_configured(), tick_ms()));
    clock_update(tick_ms());
    idle_refresh(tick_ms());
    sample_keys();
    queue_key_events();
    send_pending();
}

/**
 * show_control_change() - Show a change of control: a driver taking the
 * panel gets the host's backlight setting; the panel going idle shows the
 * idle screen.
 * @change: CONTROL_* from proto_command() or proto_check_host().
 *
 * Side effects: backlight and LCD writes; logs LOG_CONTROL (development
 * builds).
 */
static void show_control_change(uint8_t change)
{
    if (change == CONTROL_NONE)
    {
        return;
    }
    LOG_EVENT(LOG_CONTROL, change, 0u);
    if (change == CONTROL_TAKEN)
    {
        idle_leave();
        return;
    }
    idle_enter();
}

/**
 * sample_keys() - Feed the key pins to the debouncer every KEYS_SAMPLE_MS;
 * a key held while idle brightens the idle screen.
 *
 * Side effects: reads P1; updates the debounce state; may change the
 * backlight (idle_wake()).
 */
static void sample_keys(void)
{
    static uint16_t last_sample;
    uint16_t now = tick_ms();

    if ((uint16_t)(now - last_sample) < KEYS_SAMPLE_MS)
    {
        return;
    }
    last_sample = now;
    keys_sample(&g_keys, board_keys_pressed());
    if (keys_any_down(&g_keys))
    {
        idle_wake(now);
    }
}

/**
 * queue_key_events() - Queue a 03 kk ee report per key change; while the host
 * has not configured the panel, there is nobody to tell.
 *
 * Side effects: adds to the reply queue or marks the changes as reported.
 */
static void queue_key_events(void)
{
    uint8_t key;
    bool pressed;

    if (!usb_configured())
    {
        keys_forget(&g_keys);
        return;
    }
    while (keys_next_event(&g_keys, &key, &pressed))
    {
        reports_queue(GRP_KEY, key, pressed ? 1u : 0u);
    }
}

/**
 * send_pending() - Send the next queued packet when the IN endpoint is free.
 *
 * Side effects: one USB IN packet.
 */
static void send_pending(void)
{
    static FW_XDATA uint8_t packet_out[USB_PACKET];

    if (!usb_can_send())
    {
        return;
    }
    if (reports_next(packet_out))
    {
        usb_send(packet_out);
    }
}
