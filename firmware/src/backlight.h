/*
 * backlight.h - Backlight on/off (command 07), brightness (command 09) and
 * the idle level, dimmed by software PWM on timer 1: P2.0 is not a PCA pin.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef BACKLIGHT_H
#define BACKLIGHT_H

#include "platform.h"

void backlight_init(void);
void backlight_set_on(bool on);
void backlight_set_level(uint8_t level);
void backlight_set_idle(bool idle);
void backlight_set_idle_level(uint8_t level);

/* SDCC needs the interrupt handler's prototype in the file that has main(). */
void backlight_isr(void) FW_INTERRUPT(3);

#endif /* BACKLIGHT_H */
