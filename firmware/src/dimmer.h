/*
 * dimmer.h - Backlight brightness as timer phases (hardware independent, so
 * the host unit tests cover it). backlight.c turns the plan into timer 1
 * reloads and drives the pin.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef DIMMER_H
#define DIMMER_H

#include "platform.h"

/* Brightness levels: 0 = dark, 255 = always on; linear duty in between. */
#define DIMMER_LEVEL_MAX 255u

/*
 * Timer counts per PWM cycle. The timers count at 2 MHz (tick.c), so 2040
 * counts are 1.02 ms (about 980 Hz, too fast to see flicker), and one level
 * is exactly 8 counts: no division needed.
 */
#define DIMMER_PERIOD 2040u
#define DIMMER_COUNTS_PER_LEVEL 8u

/*
 * Shortest on or off phase, 20 us: long enough for the interrupt to finish
 * before the next one. Levels 1-4 and 251-254 are rounded to it.
 */
#define DIMMER_MIN_PHASE 40u

/* What the backlight pin does (dimmer_plan_t.mode) */
#define DIMMER_DARK 0u /* pin low, timer stopped */
#define DIMMER_FULL 1u /* pin high, timer stopped */
#define DIMMER_PWM 2u  /* timer 1 alternates on_counts high, off_counts low */

typedef struct
{
    uint8_t mode;        /* DIMMER_DARK, DIMMER_FULL or DIMMER_PWM */
    uint16_t on_counts;  /* timer counts with the pin high (PWM only) */
    uint16_t off_counts; /* timer counts with the pin low (PWM only) */
} dimmer_plan_t;

void dimmer_plan(bool on, uint8_t level, dimmer_plan_t *plan);
uint16_t dimmer_reload(uint16_t counts);

#endif /* DIMMER_H */
