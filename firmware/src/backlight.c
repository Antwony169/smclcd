/*
 * backlight.c - Backlight on/off and brightness on P2.0.
 *
 * Steady on and dark need no timer. In between, timer 1 (16-bit mode)
 * interrupts twice per PWM cycle: at the end of the on phase it drives the
 * pin low and loads the off phase, and the other way round. dimmer.c works
 * out the phases. Timer 1 has the higher interrupt priority, so the 1 ms tick
 * does not delay the edges.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "backlight.h"

#include "config.h"
#include "dimmer.h"
#include "hw.h"
#include "log.h"

#define T1_MODE_16BIT 0x10u
#define T1_MODE_MASK 0xF0u

/*
 * Timer 1 reloads of the two phases, split into bytes. Written by the main
 * loop only while the timer and its interrupt are stopped; read by the
 * interrupt.
 */
static volatile uint8_t g_on_high;
static volatile uint8_t g_on_low;
static volatile uint8_t g_off_high;
static volatile uint8_t g_off_low;

/*
 * Which phase is running. Kept here rather than read back from P2.0: a bit
 * test on a port reads the pin, which the backlight's driver stage could pull
 * away from what was written.
 */
static volatile bool g_phase_on;

/* Main loop only (so in ERAM, keeping internal RAM for the interrupt): the
 * state the host asked for, and whether the panel is idle (no driver: the
 * idle level, whatever the host last asked). */
static FW_XDATA bool g_switched_on;
static FW_XDATA uint8_t g_level;
static FW_XDATA bool g_idle;
static FW_XDATA uint8_t g_idle_level;

static void apply(void);
static void start_pwm(const dimmer_plan_t *plan);

/**
 * backlight_isr() - Timer 1 overflow: end the current phase, start the other.
 *
 * Side effects: toggles P2.0; reloads TH1/TL1; flips g_phase_on.
 */
void backlight_isr(void) FW_INTERRUPT(3)
{
    if (g_phase_on)
    {
        BACKLIGHT_PIN = false;
        TH1 = g_off_high;
        TL1 = g_off_low;
        g_phase_on = false;
    }
    else
    {
        BACKLIGHT_PIN = true;
        TH1 = g_on_high;
        TL1 = g_on_low;
        g_phase_on = true;
    }
}

/**
 * backlight_init() - Backlight on at full brightness; timer 1 set up but
 * stopped.
 *
 * Side effects: sets timer 1 to 16-bit mode and high interrupt priority;
 * drives P2.0 high. Call before interrupts are enabled.
 */
void backlight_init(void)
{
    TMOD = (uint8_t)((TMOD & (uint8_t)~T1_MODE_MASK) | T1_MODE_16BIT);
    PT1L = true;
    g_switched_on = true;
    g_level = DIMMER_LEVEL_MAX;
    apply();
}

/**
 * backlight_set_on() - Command 07: switch the backlight on or off. On means
 * the brightness last set by command 09.
 * @on: true for on.
 *
 * Side effects: see apply().
 */
void backlight_set_on(bool on)
{
    g_switched_on = on;
    apply();
}

/**
 * backlight_set_level() - Command 09: set the brightness used while on.
 * @level: 0 (dark) to 255 (full).
 *
 * Side effects: see apply().
 */
void backlight_set_level(uint8_t level)
{
    g_level = level;
    apply();
}

/**
 * backlight_set_idle() - Switch between the idle level and the host's
 * setting. Going idle starts at IDLE_BRIGHTNESS and resets the host's setting
 * to on at full brightness, so the next driver starts from the factory
 * behaviour.
 * @idle: true while no driver controls the panel.
 *
 * Side effects: see apply().
 */
void backlight_set_idle(bool idle)
{
    g_idle = idle;
    if (idle)
    {
        g_idle_level = IDLE_BRIGHTNESS;
        g_switched_on = true;
        g_level = DIMMER_LEVEL_MAX;
    }
    apply();
}

/**
 * backlight_set_idle_level() - The brightness while idle, e.g. raised while
 * someone presses a key.
 * @level: 0 (dark) to 255 (full).
 *
 * Side effects: see apply() (the pin changes only while idle).
 */
void backlight_set_idle_level(uint8_t level)
{
    g_idle_level = level;
    apply();
}

/**
 * apply() - Drive the pin for the current state: stop the timer, then either
 * set the pin steady or restart the PWM with the new phases.
 *
 * Side effects: stops and may restart timer 1 and its interrupt; writes
 * P2.0; logs LOG_BACKLIGHT (development builds).
 */
static void apply(void)
{
    /* static in ERAM: a local here would take internal RAM for good (SDCC
     * cannot overlay the locals of a function that calls others) */
    static FW_XDATA dimmer_plan_t plan;
    bool on = g_switched_on;
    uint8_t level = g_level;

    if (g_idle)
    {
        on = true;
        level = g_idle_level;
    }
    dimmer_plan(on, level, &plan);
    ET1 = false;
    TR1 = false;
    LOG_EVENT(LOG_BACKLIGHT, level, plan.mode);
    if (plan.mode == DIMMER_PWM)
    {
        start_pwm(&plan);
        return;
    }
    BACKLIGHT_PIN = (plan.mode == DIMMER_FULL);
}

/**
 * start_pwm() - Load both phases and start timer 1 with the on phase.
 * @plan: a DIMMER_PWM plan.
 *
 * Side effects: writes the reload bytes, TH1/TL1, TF1, P2.0; starts timer 1
 * and enables its interrupt.
 */
static void start_pwm(const dimmer_plan_t *plan)
{
    uint16_t reload = dimmer_reload(plan->off_counts);

    g_off_high = (uint8_t)(reload >> 8);
    g_off_low = (uint8_t)(reload & 0xFFu);
    reload = dimmer_reload(plan->on_counts);
    g_on_high = (uint8_t)(reload >> 8);
    g_on_low = (uint8_t)(reload & 0xFFu);
    TH1 = g_on_high;
    TL1 = g_on_low;
    g_phase_on = true;
    BACKLIGHT_PIN = true;
    TF1 = false; /* drop an overflow left over from the stopped timer */
    ET1 = true;
    TR1 = true;
}
