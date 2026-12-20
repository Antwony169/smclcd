/*
 * tick.c - 1 ms system tick on timer 2.
 *
 * The CPU runs in X1 mode (12 oscillator clocks per machine cycle): the timers
 * count at 24 MHz / 12 = 2 MHz, so 2000 counts are 1 ms. Timer 2 reloads
 * itself in hardware (16-bit auto-reload), so the tick is exactly as accurate
 * as the crystal: the idle clock keeps time with it. (Until firmware 2.0 r6
 * the tick was timer 0 reloaded by the interrupt, which lost about 20 counts
 * per millisecond: 1 % slow.) The interrupt only counts; everything else
 * (key debouncing included) runs in the main loop.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "tick.h"

#include "hw.h"
#include "log.h"

#define T2_RELOAD (65536u - 2000u) /* 1 ms at 2 MHz */
#define T2_RELOAD_HIGH ((uint8_t)(T2_RELOAD >> 8))
#define T2_RELOAD_LOW ((uint8_t)(T2_RELOAD & 0xFFu))
/* T2CON = 0: timer (not counter), 16-bit auto-reload, external input off. */
#define T2CON_AUTO_RELOAD 0x00u

static volatile uint16_t g_milliseconds; /* written by the interrupt only */

/**
 * tick_isr() - Timer 2 overflow (the hardware has already reloaded the
 * count): clear the flag, which timer 2 does not do itself, and count.
 *
 * Side effects: clears TF2; increments g_milliseconds.
 */
void tick_isr(void) FW_INTERRUPT(5)
{
    TF2 = false;
    g_milliseconds++;
}

/**
 * tick_init() - Start timer 2 as the 1 ms tick.
 *
 * Side effects: configures and starts timer 2; enables its interrupt (the
 * caller enables interrupts globally); logs LOG_TICK_STARTED (development
 * builds).
 */
void tick_init(void)
{
    T2CON = T2CON_AUTO_RELOAD;
    RCAP2H = T2_RELOAD_HIGH;
    RCAP2L = T2_RELOAD_LOW;
    TH2 = T2_RELOAD_HIGH;
    TL2 = T2_RELOAD_LOW;
    ET2 = true;
    TR2 = true;
    LOG_EVENT(LOG_TICK_STARTED, T2_RELOAD_HIGH, T2_RELOAD_LOW);
}

/**
 * tick_ms() - Milliseconds since start (wraps after 65.5 s).
 *
 * Side effects: masks the timer interrupt for two instructions, so the 16-bit
 * count is read in one piece.
 *
 * Return: the count.
 */
uint16_t tick_ms(void)
{
    uint16_t now;

    ET2 = false;
    now = g_milliseconds;
    ET2 = true;
    return now;
}

/**
 * tick_wait_ms() - Busy-wait (interrupts must be enabled).
 * @milliseconds: how long.
 *
 * Side effects: none besides the time spent.
 */
void tick_wait_ms(uint16_t milliseconds)
{
    uint16_t start = tick_ms();

    while ((uint16_t)(tick_ms() - start) < milliseconds)
    {
        /* waiting */
    }
}
