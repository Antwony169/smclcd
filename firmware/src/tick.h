/*
 * tick.h - 1 ms system tick (timer 2, hardware auto-reload).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef TICK_H
#define TICK_H

#include "platform.h"

void tick_init(void);
uint16_t tick_ms(void);
void tick_wait_ms(uint16_t milliseconds);

/* SDCC needs the interrupt handler's prototype in the file that has main(). */
void tick_isr(void) FW_INTERRUPT(5);

#endif /* TICK_H */
