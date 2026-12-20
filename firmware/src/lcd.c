/*
 * lcd.c - HD44780-compatible 2x16 LCD on an 8-bit bus: data P0, RS P3.5,
 * RW P3.6, E P3.7 (docs/HARDWARE.md).
 *
 * Timing: at 2 MIPS every instruction takes 0.5 us, longer than the
 * HD44780's minimum enable pulse (450 ns at 5 V) and its data setup and hold
 * times, so one NOP of margin around the enable pulse is enough. Every
 * transfer waits for the busy flag, with a timeout so a missing or broken
 * module cannot hang the firmware.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "lcd.h"

#include "hw.h"
#include "log.h"
#include "tick.h"

#define BUSY_FLAG 0x80u
/* Status reads before giving up: about 5 ms. */
#define BUSY_POLLS 1000u
/* Open-drain bus: all ones lets the LCD drive it. */
#define BUS_RELEASED 0xFFu
/* Function set: 8-bit bus, 2 lines, 5x8 font. */
#define INSTR_FUNCTION 0x38u
#define INSTR_OFF 0x08u
#define INSTR_CLEAR 0x01u
#define INSTR_ENTRY_INC 0x06u
/* Display on, no cursor. */
#define INSTR_ON 0x0Cu
#define INSTR_SET_DDRAM 0x80u
#define LINE2_ADDRESS 0x40u
#define LINE_LENGTH 16u
#define POWER_ON_WAIT_MS 50u

static uint8_t bus_read(bool register_select);
static void wait_ready(void);
static void bus_write(bool register_select, uint8_t value);
static void pulse_enable(uint8_t value);
static void fill_line(uint8_t address, uint8_t character);

/**
 * lcd_init() - Initialize the LCD after power-up (HD44780 datasheet, figure
 * 23).
 *
 * Side effects: about 57 ms of waiting; LCD bus transfers; the display ends
 * up cleared and on, without a cursor.
 */
void lcd_init(void)
{
    LCD_E = false;
    /* The function sets below are instructions; P3.5 resets high. */
    LCD_RS = false;
    tick_wait_ms(POWER_ON_WAIT_MS); /* power-on: more than 40 ms */
    pulse_enable(INSTR_FUNCTION);   /* before the busy flag can be used */
    tick_wait_ms(5u);
    pulse_enable(INSTR_FUNCTION);
    tick_wait_ms(1u);
    pulse_enable(INSTR_FUNCTION);
    tick_wait_ms(1u);
    lcd_instr(INSTR_FUNCTION);
    lcd_instr(INSTR_OFF);
    lcd_instr(INSTR_CLEAR);
    lcd_instr(INSTR_ENTRY_INC);
    lcd_instr(INSTR_ON);
    /* After the clear, the address counter is 0 and the busy flag clear: a
     * different status means the power-up sequence did not take. */
    LOG_EVENT(LOG_LCD_READY, lcd_status(), 0u);
}

/**
 * lcd_instr() - Send an instruction (RS = 0).
 * @instruction: the HD44780 instruction byte.
 *
 * Side effects: waits for the busy flag; one bus write.
 */
void lcd_instr(uint8_t instruction)
{
    bus_write(false, instruction);
}

/**
 * lcd_data() - Write a byte to DDRAM or CGRAM (RS = 1).
 * @value: the byte.
 *
 * Side effects: waits for the busy flag; one bus write.
 */
void lcd_data(uint8_t value)
{
    bus_write(true, value);
}

/**
 * lcd_status() - Read the busy flag (bit 7) and the address counter.
 *
 * Side effects: one bus read.
 *
 * Return: the status byte.
 */
uint8_t lcd_status(void)
{
    return bus_read(false);
}

/**
 * lcd_read() - Read the byte at the address counter (which then advances).
 *
 * Side effects: waits for the busy flag; one bus read.
 *
 * Return: the byte.
 */
uint8_t lcd_read(void)
{
    wait_ready();
    return bus_read(true);
}

/**
 * lcd_text() - Write a NUL-terminated string from a DDRAM address on.
 * @address: DDRAM address (0x00 line 1, 0x40 line 2).
 * @text: the string.
 *
 * Side effects: LCD bus writes.
 */
void lcd_text(uint8_t address, const char *text)
{
    uint8_t index = 0u;

    lcd_instr((uint8_t)(INSTR_SET_DDRAM | address));
    while ((index < LINE_LENGTH) && (text[index] != '\0'))
    {
        lcd_data((uint8_t)text[index]);
        index++;
    }
}

/**
 * lcd_fill() - Fill both lines with one character, then go to line 1.
 * @character: the character code.
 *
 * Side effects: 34 LCD bus writes.
 */
void lcd_fill(uint8_t character)
{
    fill_line(0x00u, character);
    fill_line(LINE2_ADDRESS, character);
    lcd_instr(INSTR_SET_DDRAM);
}

/**
 * bus_read() - One read cycle.
 * @register_select: false for the status, true for data.
 *
 * Side effects: drives RS, RW and E; releases the data bus.
 *
 * Return: the byte the LCD put on the bus.
 */
static uint8_t bus_read(bool register_select)
{
    uint8_t value;

    LCD_BUS = BUS_RELEASED;
    LCD_RS = register_select;
    LCD_RW = true;
    NOP();
    LCD_E = true;
    NOP();
    value = LCD_BUS;
    LCD_E = false;
    return value;
}

/**
 * wait_ready() - Wait until the LCD's busy flag clears, at most BUSY_POLLS
 * reads.
 *
 * Side effects: status reads; logs LOG_LCD_TIMEOUT if it stays busy.
 */
static void wait_ready(void)
{
    uint16_t polls;

    for (polls = 0u; polls < BUSY_POLLS; polls++)
    {
        if ((bus_read(false) & BUSY_FLAG) == 0u)
        {
            return;
        }
    }
    LOG_EVENT(LOG_LCD_TIMEOUT, 0u, 0u);
}

/**
 * bus_write() - Wait for the LCD, then one write cycle.
 * @register_select: false for an instruction, true for data.
 * @value: the byte.
 *
 * Side effects: drives RS, RW, E and the data bus.
 */
static void bus_write(bool register_select, uint8_t value)
{
    wait_ready();
    LCD_RS = register_select;
    pulse_enable(value);
}

/**
 * pulse_enable() - Put a byte on the bus with RW = 0 and pulse E.
 * @value: the byte.
 *
 * Side effects: drives RW, E and the data bus; releases the bus afterwards.
 * RS is left as the caller set it (0 for the power-up function sets).
 */
static void pulse_enable(uint8_t value)
{
    LCD_RW = false;
    LCD_BUS = value;
    NOP();
    LCD_E = true;
    NOP();
    LCD_E = false;
    LCD_BUS = BUS_RELEASED;
}

/**
 * fill_line() - Write one character to all 16 cells of a line.
 * @address: DDRAM address of the line's first cell.
 * @character: the character code.
 *
 * Side effects: 17 LCD bus writes.
 */
static void fill_line(uint8_t address, uint8_t character)
{
    uint8_t cell;

    lcd_instr((uint8_t)(INSTR_SET_DDRAM | address));
    for (cell = 0u; cell < LINE_LENGTH; cell++)
    {
        lcd_data(character);
    }
}
