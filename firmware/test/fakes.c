/*
 * fakes.c - Host-side stand-ins for lcd.c, board.c and backlight.c (link-time
 * substitution): every call is recorded in g_fake.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "fakes.h"

#include <stdio.h>
#include <string.h>

#include "backlight.h"
#include "board.h"
#include "lcd.h"

fake_hw_t g_fake;

static void record(const char *what, unsigned int value);

/**
 * fake_reset() - Forget all recorded calls; status 0, reads start at 'A'.
 *
 * Side effects: clears g_fake.
 */
void fake_reset(void)
{
    memset(&g_fake, 0, sizeof(g_fake));
    g_fake.read_next = (uint8_t)'A';
}

/**
 * fake_called() - Whether a call was recorded.
 * @call: the recorded text, e.g. "backlight 1".
 *
 * Side effects: none.
 *
 * Return: true if it was.
 */
bool fake_called(const char *call)
{
    int index;

    for (index = 0; index < g_fake.count; index++)
    {
        if (strcmp(g_fake.calls[index], call) == 0)
        {
            return true;
        }
    }
    return false;
}

/**
 * record() - Append "what value" (value in hex) to the call log.
 * @what: the call's name.
 * @value: its argument.
 *
 * Side effects: writes g_fake (drops calls beyond FAKE_LOG_MAX).
 */
static void record(const char *what, unsigned int value)
{
    if (g_fake.count >= FAKE_LOG_MAX)
    {
        return;
    }
    (void)snprintf(g_fake.calls[g_fake.count], sizeof(g_fake.calls[0]),
                   "%s %02x", what, value);
    g_fake.count++;
}

/* ---- lcd.h ---- */

void lcd_init(void)
{
    record("init", 0u);
}
void lcd_instr(uint8_t instruction)
{
    record("instr", instruction);
}
void lcd_data(uint8_t value)
{
    record("data", value);
}
uint8_t lcd_status(void)
{
    return g_fake.status;
}
void lcd_text(uint8_t address, const char *text)
{
    (void)text;
    record("text", address);
}
void lcd_fill(uint8_t character)
{
    record("fill", character);
}

/**
 * lcd_read() - Fake read: 'A', 'B', 'C', ... on successive calls.
 *
 * Side effects: increments g_fake.read_next.
 *
 * Return: the next letter.
 */
uint8_t lcd_read(void)
{
    uint8_t value = g_fake.read_next;

    g_fake.read_next++;
    return value;
}

/* ---- board.h ---- */

void board_init(void)
{
    record("board_init", 0u);
}
uint8_t board_keys_pressed(void)
{
    return 0u;
}
void board_set_outputs(uint8_t which, bool value)
{
    record(which == 0u ? "out_txd" : "out_rxd", value ? 1u : 0u);
}
void board_watchdog_start(void)
{
    record("wdt_start", 0u);
}
void board_watchdog_service(void)
{
    record("wdt_service", 0u);
}
void board_reboot(void)
{
    record("reboot", 0u);
}
void board_enter_bootloader(void)
{
    record("bootloader", 0u);
}

/* ---- backlight.h ---- */

void backlight_init(void)
{
    record("backlight_init", 0u);
}
void backlight_set_on(bool on)
{
    record("backlight", on ? 1u : 0u);
}
void backlight_set_level(uint8_t level)
{
    record("brightness", level);
}
void backlight_set_idle(bool idle)
{
    record("idle", idle ? 1u : 0u);
}
void backlight_set_idle_level(uint8_t level)
{
    record("idle_level", level);
}
void backlight_isr(void)
{
}
