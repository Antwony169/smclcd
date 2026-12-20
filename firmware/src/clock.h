/*
 * clock.h - Time of day for the idle screen (hardware independent, so the
 * host unit tests cover it).
 *
 * The panel has no clock chip: the host sets the time (command 0B, local
 * time, 24 hours) and the 1 ms tick, derived from the 24 MHz crystal, keeps
 * it until the next update. Until the first update the time is unknown and
 * the idle screen stays blank.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef CLOCK_H
#define CLOCK_H

#include "platform.h"

void clock_init(void);
bool clock_set(uint8_t hours, uint8_t minutes, uint8_t seconds);
void clock_update(uint16_t now);
bool clock_valid(void);
uint8_t clock_hours(void);
uint8_t clock_minutes(void);
bool clock_take_change(void);

#endif /* CLOCK_H */
