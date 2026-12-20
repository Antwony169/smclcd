/*
 * idle.c - The screen while no driver controls the panel (see idle.h).
 *
 * A key press raises the backlight to IDLE_WAKE_BRIGHTNESS until IDLE_WAKE_MS
 * after the last key is let go.
 *
 * Clock layout, 13 of the 16 columns: a blank column, two big digits (3
 * columns each), a colon of two ROM middle dots, two big digits, blank.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "idle.h"

#include "backlight.h"
#include "bigfont.h"
#include "clock.h"
#include "config.h"
#include "lcd.h"

#define LCD_COLUMNS 16u
#define LINE_UPPER 0x00u /* DDRAM address of each line */
#define LINE_LOWER 0x40u
#define INSTR_SET_CGRAM 0x40u
#define INSTR_SET_DDRAM 0x80u
/* Custom character rows: the LCD ignores bits 5-7, and setting them keeps
 * a blank row from being a 0 byte. */
#define CGRAM_FILLER 0xE0u
#define COLON_DOT 0xA5u /* ROM A00: middle dot */
#define CLOCK_FIRST_COLUMN 1u

/* Main loop only. */
static FW_XDATA bool g_showing;         /* the idle screen is up */
static FW_XDATA bool g_awake;           /* brightened by a key */
static FW_XDATA uint16_t g_last_key_ms; /* tick_ms() a key was last down */

static void end_wake(uint16_t now);
static void draw(void);
static void load_glyphs(void);
static void draw_clock_line(bool lower);
static void put_number(uint8_t value, bool lower);
static void put_digit(uint8_t digit, bool lower);

/**
 * idle_enter() - Show the idle screen: the LCD reset to a known state (clear,
 * display on, cursor off, whatever the last driver left), the backlight at
 * IDLE_BRIGHTNESS, then the clock, blank or banner.
 *
 * Side effects: LCD writes (about 50 ms); backlight change.
 */
void idle_enter(void)
{
    g_showing = true;
    g_awake = false;
    backlight_set_idle(true);
    lcd_init();
    draw();
}

/**
 * idle_leave() - A driver took control: stop drawing the idle screen and give
 * the backlight back to the host's setting. The driver redraws everything,
 * its custom characters included.
 *
 * Side effects: backlight change.
 */
void idle_leave(void)
{
    g_showing = false;
    g_awake = false;
    backlight_set_idle(false);
}

/**
 * idle_wake() - A key is down: brighten the idle screen, or keep it bright.
 * @now: tick_ms().
 *
 * Side effects: backlight change on the first call; nothing while a driver
 * controls the panel.
 */
void idle_wake(uint16_t now)
{
    if (!g_showing)
    {
        return;
    }
    g_last_key_ms = now;
    if (g_awake)
    {
        return;
    }
    g_awake = true;
    backlight_set_idle_level(IDLE_WAKE_BRIGHTNESS);
}

/**
 * idle_refresh() - Call every main-loop pass: dim again IDLE_WAKE_MS after the
 * last key, and redraw when the time changed (new minute, or the host set
 * it).
 * @now: tick_ms().
 *
 * Side effects: backlight change and LCD writes, while idle.
 */
void idle_refresh(uint16_t now)
{
    end_wake(now);
    if (!clock_take_change() || !g_showing)
    {
        return;
    }
    draw();
}

/**
 * end_wake() - Back to the idle level once no key has been down for
 * IDLE_WAKE_MS.
 * @now: tick_ms().
 *
 * Side effects: backlight change when the time is up.
 */
static void end_wake(uint16_t now)
{
    if (!g_awake || ((uint16_t)(now - g_last_key_ms) < IDLE_WAKE_MS))
    {
        return;
    }
    g_awake = false;
    backlight_set_idle_level(IDLE_BRIGHTNESS);
}

/**
 * draw() - The idle screen's content (the LCD is already cleared once).
 *
 * Side effects: LCD writes.
 */
static void draw(void)
{
    if (!clock_valid())
    {
#if FW_DEV
        lcd_text(LINE_UPPER, "smclcd firmware");
        lcd_text(LINE_LOWER, "fw " FW_VERSION_TEXT " dev");
#endif
        return;
    }
    load_glyphs();
    draw_clock_line(false);
    draw_clock_line(true);
}

/**
 * load_glyphs() - Write the big font's custom characters to CGRAM (a driver
 * may have replaced them while it had control).
 *
 * Side effects: LCD writes; leaves the address counter in CGRAM.
 */
static void load_glyphs(void)
{
    uint8_t glyph;
    uint8_t row;

    lcd_instr(INSTR_SET_CGRAM);
    for (glyph = 0u; glyph < BIGFONT_GLYPHS; glyph++)
    {
        for (row = 0u; row < BIGFONT_GLYPH_ROWS; row++)
        {
            lcd_data((uint8_t)(bigfont_glyph_row(glyph, row) | CGRAM_FILLER));
        }
    }
}

/**
 * draw_clock_line() - One line of the clock, all 16 columns.
 * @lower: false for the upper line, true for the lower.
 *
 * Side effects: LCD writes.
 */
static void draw_clock_line(bool lower)
{
    uint8_t column;
    uint8_t line = LINE_UPPER;

    if (lower)
    {
        line = LINE_LOWER;
    }
    lcd_instr((uint8_t)(INSTR_SET_DDRAM | line));
    lcd_data(BIGFONT_SPACE);
    put_number(clock_hours(), lower);
    lcd_data(COLON_DOT);
    put_number(clock_minutes(), lower);
    column = (uint8_t)(CLOCK_FIRST_COLUMN + (4u * BIGFONT_WIDTH) + 1u);
    for (; column < LCD_COLUMNS; column++)
    {
        lcd_data(BIGFONT_SPACE);
    }
}

/**
 * put_number() - Two big digits, with a leading zero.
 * @value: 0-99.
 * @lower: which line of the digits.
 *
 * Side effects: LCD writes.
 */
static void put_number(uint8_t value, bool lower)
{
    put_digit((uint8_t)(value / 10u), lower);
    put_digit((uint8_t)(value % 10u), lower);
}

/**
 * put_digit() - One line of one big digit.
 * @digit: 0-9.
 * @lower: which line.
 *
 * Side effects: LCD writes.
 */
static void put_digit(uint8_t digit, bool lower)
{
    static FW_XDATA uint8_t cells[BIGFONT_WIDTH];
    uint8_t index;

    bigfont_digit(digit, lower, cells);
    for (index = 0u; index < BIGFONT_WIDTH; index++)
    {
        lcd_data(cells[index]);
    }
}
