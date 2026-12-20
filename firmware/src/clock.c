/*
 * clock.c - Time of day for the idle screen (see clock.h).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "clock.h"

#define MS_PER_SECOND 1000u
#define SECONDS_PER_MINUTE 60u
#define MINUTES_PER_HOUR 60u
#define HOURS_PER_DAY 24u

/* Main loop only (ERAM: internal RAM is scarce). */
static FW_XDATA bool g_valid;        /* the host has set the time */
static FW_XDATA bool g_changed;      /* HH:MM or g_valid changed */
static FW_XDATA uint8_t g_hours;     /* 0-23 */
static FW_XDATA uint8_t g_minutes;   /* 0-59 */
static FW_XDATA uint8_t g_seconds;   /* 0-59 */
static FW_XDATA uint16_t g_ms;       /* milliseconds into this second */
static FW_XDATA uint16_t g_last_now; /* tick_ms() at the last update */

static void next_second(void);

/**
 * clock_init() - Time unknown.
 *
 * Side effects: resets the module's state.
 */
void clock_init(void)
{
    g_valid = false;
    g_changed = false;
    g_hours = 0u;
    g_minutes = 0u;
    g_seconds = 0u;
    g_ms = 0u;
    g_last_now = 0u;
}

/**
 * clock_set() - Command 0B: set the time of day.
 * @hours: 0-23.
 * @minutes: 0-59.
 * @seconds: 0-59.
 *
 * The milliseconds restart at 0; the time since the last clock_update() (one
 * main-loop pass) is counted into the new second.
 *
 * Side effects: updates the module's state; marks a change.
 *
 * Return: true if the time was valid and set, false (nothing changed) if not.
 */
bool clock_set(uint8_t hours, uint8_t minutes, uint8_t seconds)
{
    if ((hours >= HOURS_PER_DAY) || (minutes >= MINUTES_PER_HOUR) ||
        (seconds >= SECONDS_PER_MINUTE))
    {
        return false;
    }
    g_hours = hours;
    g_minutes = minutes;
    g_seconds = seconds;
    g_ms = 0u;
    g_valid = true;
    g_changed = true;
    return true;
}

/**
 * clock_update() - Advance the time by the milliseconds since the last call.
 * @now: tick_ms(). Call at least every 65 s (every main-loop pass).
 *
 * Side effects: updates the module's state; marks a change at each new
 * minute.
 */
void clock_update(uint16_t now)
{
    uint16_t elapsed = (uint16_t)(now - g_last_now);

    g_last_now = now;
    if (!g_valid)
    {
        return;
    }
    g_ms = (uint16_t)(g_ms + elapsed);
    while (g_ms >= MS_PER_SECOND)
    {
        g_ms = (uint16_t)(g_ms - MS_PER_SECOND);
        next_second();
    }
}

/**
 * clock_valid() - Whether the host has set the time since start-up.
 *
 * Side effects: none.
 *
 * Return: true if it has.
 */
bool clock_valid(void)
{
    return g_valid;
}

/**
 * clock_hours() - The hour, 0-23 (0 while the time is unknown).
 *
 * Side effects: none.
 *
 * Return: the hour.
 */
uint8_t clock_hours(void)
{
    return g_hours;
}

/**
 * clock_minutes() - The minute, 0-59 (0 while the time is unknown).
 *
 * Side effects: none.
 *
 * Return: the minute.
 */
uint8_t clock_minutes(void)
{
    return g_minutes;
}

/**
 * clock_take_change() - Whether HH:MM changed (or the time was set) since
 * the last call: the idle screen redraws then.
 *
 * Side effects: clears the change mark.
 *
 * Return: true once per change.
 */
bool clock_take_change(void)
{
    bool changed = g_changed;

    g_changed = false;
    return changed;
}

/**
 * next_second() - Count one second, carrying into minutes, hours and the
 * next day.
 *
 * Side effects: updates the time; marks a change at each new minute.
 */
static void next_second(void)
{
    g_seconds++;
    if (g_seconds < SECONDS_PER_MINUTE)
    {
        return;
    }
    g_seconds = 0u;
    g_changed = true;
    g_minutes++;
    if (g_minutes < MINUTES_PER_HOUR)
    {
        return;
    }
    g_minutes = 0u;
    g_hours++;
    if (g_hours < HOURS_PER_DAY)
    {
        return;
    }
    g_hours = 0u;
}
