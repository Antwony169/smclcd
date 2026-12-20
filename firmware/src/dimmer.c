/*
 * dimmer.c - Backlight brightness as timer phases (see dimmer.h).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "dimmer.h"

static uint16_t clamp_phase(uint16_t counts);

/**
 * dimmer_plan() - Work out how the backlight pin is driven.
 * @on: whether the backlight is switched on (command 07).
 * @level: brightness, 0 to DIMMER_LEVEL_MAX (command 09).
 * @plan: filled in: the mode, and for DIMMER_PWM the two phase lengths.
 *
 * Off or level 0 is dark, level 255 is steady on (no interrupts at all), and
 * anything between is a duty of level/255, each phase at least
 * DIMMER_MIN_PHASE counts.
 *
 * Side effects: none.
 */
void dimmer_plan(bool on, uint8_t level, dimmer_plan_t *plan)
{
    uint16_t on_counts;

    plan->on_counts = 0u;
    plan->off_counts = 0u;
    if ((!on) || (level == 0u))
    {
        plan->mode = DIMMER_DARK;
        return;
    }
    if (level == DIMMER_LEVEL_MAX)
    {
        plan->mode = DIMMER_FULL;
        return;
    }
    on_counts = (uint16_t)((uint16_t)level * DIMMER_COUNTS_PER_LEVEL);
    plan->mode = DIMMER_PWM;
    plan->on_counts = clamp_phase(on_counts);
    plan->off_counts = clamp_phase((uint16_t)(DIMMER_PERIOD - on_counts));
}

/**
 * dimmer_reload() - The 16-bit timer value that overflows after @counts.
 * @counts: phase length in timer counts (1 to 65535).
 *
 * Side effects: none.
 *
 * Return: 65536 - @counts, for TH1:TL1 in timer mode 1.
 */
uint16_t dimmer_reload(uint16_t counts)
{
    return (uint16_t)(0u - counts);
}

/**
 * clamp_phase() - Lengthen a phase to DIMMER_MIN_PHASE if it is shorter.
 * @counts: the phase length.
 *
 * Side effects: none.
 *
 * Return: the phase length to use.
 */
static uint16_t clamp_phase(uint16_t counts)
{
    if (counts < DIMMER_MIN_PHASE)
    {
        return DIMMER_MIN_PHASE;
    }
    return counts;
}
