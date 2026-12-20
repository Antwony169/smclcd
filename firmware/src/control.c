/*
 * control.c - Whether a driver is controlling the panel (see control.h).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "control.h"

#include "proto.h"

/* Main loop only. */
static FW_XDATA bool g_controlled;     /* a driver is controlling the panel */
static FW_XDATA bool g_watched;        /* that driver sends keepalives */
static FW_XDATA uint16_t g_last_heard; /* tick_ms() of its last command */

static uint8_t release(uint8_t reason);

/**
 * control_init() - Start idle: no driver yet.
 *
 * Side effects: resets the module's state.
 */
void control_init(void)
{
    g_controlled = false;
    g_watched = false;
    g_last_heard = 0u;
}

/**
 * control_command() - Note a checked command from the host.
 * @group: the command's group (byte 1).
 * @sub: its first payload byte (byte 2).
 * @now: tick_ms().
 *
 * The revision request and the time do not take control (a driver probing
 * the panel, or the set-time tool, is not drawing); 0A 00 gives it back;
 * everything else, the keepalive included, takes it.
 *
 * Side effects: updates the module's state.
 *
 * Return: CONTROL_TAKEN, CONTROL_RELEASED or CONTROL_NONE.
 */
uint8_t control_command(uint8_t group, uint8_t sub, uint16_t now)
{
    g_last_heard = now;
    if ((group == GRP_REVISION) || (group == GRP_TIME))
    {
        return CONTROL_NONE;
    }
    if ((group == GRP_CONTROL) && (sub == SUB_RELEASE))
    {
        return release(CONTROL_RELEASED);
    }
    if ((group == GRP_CONTROL) && (sub == SUB_KEEPALIVE))
    {
        g_watched = true;
    }
    if (g_controlled)
    {
        return CONTROL_NONE;
    }
    g_controlled = true;
    return CONTROL_TAKEN;
}

/**
 * control_check() - Called every main-loop pass: has the driver gone?
 * @configured: whether the host has the panel configured (usb_configured()).
 * @now: tick_ms().
 *
 * Side effects: updates the module's state.
 *
 * Return: CONTROL_HOST_GONE, CONTROL_SILENT or CONTROL_NONE.
 */
uint8_t control_check(bool configured, uint16_t now)
{
    if (!g_controlled)
    {
        return CONTROL_NONE;
    }
    if (!configured)
    {
        return release(CONTROL_HOST_GONE);
    }
    if (g_watched && ((uint16_t)(now - g_last_heard) >= CONTROL_TIMEOUT_MS))
    {
        return release(CONTROL_SILENT);
    }
    return CONTROL_NONE;
}

/**
 * release() - Back to idle, if a driver had control.
 * @reason: what to report when it had (CONTROL_RELEASED, ...).
 *
 * Side effects: updates the module's state.
 *
 * Return: @reason, or CONTROL_NONE if the panel was already idle.
 */
static uint8_t release(uint8_t reason)
{
    bool was_controlled = g_controlled;

    g_controlled = false;
    g_watched = false;
    if (!was_controlled)
    {
        return CONTROL_NONE;
    }
    return reason;
}
