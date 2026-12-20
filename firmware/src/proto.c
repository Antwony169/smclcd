/*
 * proto.c - The panel protocol's commands from the host.
 *
 * Packets are 16 bytes: 0xBB, the group, its payload, and a checksum that
 * makes all 16 bytes sum to 0. Packets with a wrong first byte or checksum
 * are ignored, as by the factory firmware. Commands (group, payload):
 *
 * - 01: firmware revision; reply 01 major minor.
 * - 02 00 ii: LCD instruction ii.
 * - 02 01: LCD status; reply 02 01 status.
 * - 02 02 cc...: LCD data, up to 12 bytes, NUL-terminated.
 * - 02 03: read 12 bytes at the LCD's address counter; reply 02 03 d0..d11.
 * - 04 00 vv: output P3.1 = bit 0 of vv, P3.0 low.
 * - 04 01 vv: output P3.0 = bit 0 of vv, P3.1 low.
 * - 05: fill the screen with full blocks (0xFF).
 * - 06: fill the screen with spaces.
 * - 07 vv: backlight on if bit 0 of vv is set, else off.
 * - 08: reboot (USB detach, watchdog reset).
 * - 09 ll: brightness while on, 0 dark to 255 full; starts at 255. New in
 *   firmware 2.0: hosts send it only after the revision request says 2.x.
 * - 0A 00: release: the driver is done; the panel goes idle (new in 2.0).
 * - 0A 01: keepalive, at least every second from a driver that sends it;
 *   reply 0A 01 f, f = 1 if the panel was idle (the screen was reset, so
 *   redraw it). Once a driver has sent one, 5 s of silence means idle.
 * - 0B hh mm ss: set the time of day (local, 24 hours) for the idle clock;
 *   does not take control (new in 2.0).
 * - F0 'B' 'O' 'O' 'T': restart into the USB bootloader (development builds
 *   only).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "proto.h"

#include "backlight.h"
#include "board.h"
#include "clock.h"
#include "config.h"
#include "control.h"
#include "lcd.h"
#include "log.h"
#include "reports.h"
#if FW_DEV
#include "bootloader.h"
#endif

#define LCD_FULL_BLOCK 0xFFu
#define LCD_SPACE 0x20u

static void dispatch_group(const uint8_t *packet, uint8_t change);
static void command_lcd(const uint8_t *packet);
static void write_lcd_data(const uint8_t *packet);
static void read_lcd_data(void);
static void command_bootloader(const uint8_t *packet);
static void command_control(uint8_t sub, uint8_t change);
static void command_time(const uint8_t *packet);

/**
 * proto_init() - Start with no driver in control.
 *
 * Side effects: resets the control state.
 */
void proto_init(void)
{
    control_init();
}

/**
 * proto_command() - Check and carry out one command from the host.
 * @packet: the REPORT_LEN bytes received.
 * @now: tick_ms().
 *
 * Side effects: whatever the command does (LCD, backlight, outputs, replies
 * queued in the reports module, reboot); updates the control state.
 *
 * Return: the control change (CONTROL_TAKEN, CONTROL_RELEASED or
 * CONTROL_NONE) for the caller to show; CONTROL_NONE for a bad packet.
 */
uint8_t proto_command(const uint8_t *packet, uint16_t now)
{
    uint8_t change;

    if (!reports_checksum_ok(packet))
    {
        LOG_EVENT(LOG_BAD_PACKET, packet[0], packet[1]);
        return CONTROL_NONE;
    }
    change = control_command(packet[1], packet[2], now);
    dispatch_group(packet, change);
    return change;
}

/**
 * proto_check_host() - Has the controlling driver gone (host gone, or a
 * keepalive driver silent too long)?
 * @configured: usb_configured().
 * @now: tick_ms().
 *
 * Side effects: updates the control state.
 *
 * Return: CONTROL_HOST_GONE, CONTROL_SILENT or CONTROL_NONE.
 */
uint8_t proto_check_host(bool configured, uint16_t now)
{
    return control_check(configured, now);
}

/**
 * dispatch_group() - Carry out a checked command by its group (byte 1).
 * @packet: the checked packet.
 * @change: what the command changed in the control state.
 *
 * Side effects: see proto_command().
 */
static void dispatch_group(const uint8_t *packet, uint8_t change)
{
    switch (packet[1])
    {
    case GRP_REVISION:
        reports_queue(GRP_REVISION, FW_MAJOR, FW_MINOR);
        break;
    case GRP_LCD:
        command_lcd(packet);
        break;
    case GRP_OUTPUTS:
        board_set_outputs(packet[2], (packet[3] & 1u) != 0u);
        break;
    case GRP_FILL:
        lcd_fill(LCD_FULL_BLOCK);
        break;
    case GRP_CLEAR:
        lcd_fill(LCD_SPACE);
        break;
    case GRP_BACKLIGHT:
        backlight_set_on((packet[2] & 1u) != 0u);
        break;
    case GRP_BRIGHTNESS:
        backlight_set_level(packet[2]);
        break;
    case GRP_REBOOT:
        board_reboot();
        break;
    case GRP_CONTROL:
        command_control(packet[2], change);
        break;
    case GRP_TIME:
        command_time(packet);
        break;
    case GRP_BOOTLOADER:
        command_bootloader(packet);
        break;
    default:
        LOG_EVENT(LOG_UNKNOWN_CMD, packet[1], packet[2]);
        break;
    }
}

/**
 * command_lcd() - Group 02: an LCD instruction, data, status or read.
 * @packet: the checked packet.
 *
 * Side effects: LCD bus transfers; may queue a reply.
 */
static void command_lcd(const uint8_t *packet)
{
    switch (packet[2])
    {
    case SUB_INSTR:
        lcd_instr(packet[3]);
        break;
    case SUB_DATA:
        write_lcd_data(packet);
        break;
    case SUB_STATUS:
        reports_queue(GRP_LCD, SUB_STATUS, lcd_status());
        break;
    case SUB_READ:
        read_lcd_data();
        break;
    default:
        LOG_EVENT(LOG_UNKNOWN_CMD, GRP_LCD, packet[2]);
        break;
    }
}

/**
 * write_lcd_data() - Write the packet's data bytes (3 to 14, up to a NUL).
 * @packet: the checked packet.
 *
 * Side effects: LCD data writes.
 */
static void write_lcd_data(const uint8_t *packet)
{
    uint8_t index;

    for (index = 3u; index < (REPORT_LEN - 1u); index++)
    {
        if (packet[index] == 0u)
        {
            return;
        }
        lcd_data(packet[index]);
    }
}

/**
 * read_lcd_data() - Read REPORT_DATA_MAX bytes at the LCD's address counter
 * and queue them as the long reply 02 03 d0..d11.
 *
 * Side effects: LCD reads (the address counter advances); queues a reply.
 */
static void read_lcd_data(void)
{
    /* static in ERAM: a local here would take internal RAM for good (SDCC
     * cannot overlay the locals of a function that calls others) */
    static FW_XDATA uint8_t data[REPORT_DATA_MAX];
    uint8_t index;

    for (index = 0u; index < REPORT_DATA_MAX; index++)
    {
        data[index] = lcd_read();
    }
    reports_queue_data(GRP_LCD, SUB_READ, data, REPORT_DATA_MAX);
}

/**
 * command_bootloader() - Group F0: restart into the USB bootloader, if this
 * is a development build and the packet carries 'B' 'O' 'O' 'T'.
 * @packet: the checked packet.
 *
 * Side effects: development builds jump to the bootloader (no return);
 * production builds log nothing and ignore it, like any unknown group.
 */
static void command_bootloader(const uint8_t *packet)
{
#if FW_DEV
    if ((packet[2] == MAGIC_B) && (packet[3] == MAGIC_O) &&
        (packet[4] == MAGIC_O) && (packet[5] == MAGIC_T))
    {
        board_enter_bootloader();
    }
#else
    (void)packet;
#endif
}

/**
 * command_control() - Group 0A: release or keepalive. The control state has
 * already been updated; the caller shows the change.
 * @sub: 00 release, 01 keepalive.
 * @change: the control change the command caused.
 *
 * Side effects: a keepalive queues the reply 0A 01 f (f = 1 if the panel was
 * idle until now).
 */
static void command_control(uint8_t sub, uint8_t change)
{
    if (sub == SUB_KEEPALIVE)
    {
        reports_queue(GRP_CONTROL, SUB_KEEPALIVE,
                      (change == CONTROL_TAKEN) ? 1u : 0u);
        return;
    }
#if FW_LOG
    /* Only a log entry: without FW_LOG the branch would be empty (SDCC
     * warning 110). */
    if (sub != SUB_RELEASE)
    {
        LOG_EVENT(LOG_UNKNOWN_CMD, GRP_CONTROL, sub);
    }
#endif
}

/**
 * command_time() - Group 0B: set the idle clock to hh:mm:ss.
 * @packet: the checked packet.
 *
 * Side effects: sets the clock; an invalid time is ignored (and logged in
 * development builds).
 */
static void command_time(const uint8_t *packet)
{
    bool valid = clock_set(packet[2], packet[3], packet[4]);

#if FW_LOG
    if (!valid)
    {
        LOG_EVENT(LOG_BAD_TIME, packet[2], packet[3]);
    }
#else
    (void)valid;
#endif
}
