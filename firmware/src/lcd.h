/*
 * lcd.h - HD44780-compatible 2x16 LCD on an 8-bit bus.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef LCD_H
#define LCD_H

#include "platform.h"

void lcd_init(void);
void lcd_instr(uint8_t instruction);
void lcd_data(uint8_t value);
uint8_t lcd_status(void);
uint8_t lcd_read(void);
void lcd_text(uint8_t address, const char *text);
void lcd_fill(uint8_t character);

#endif /* LCD_H */
