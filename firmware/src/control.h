/*
 * control.h - Whether a driver is controlling the panel (hardware
 * independent, so the host unit tests cover it).
 *
 * The panel is idle (blank, dim) until a driver sends a command, and goes
 * idle again when the driver says it is done (0A 00), when the host goes
 * away (USB reset or deconfigured), or when a driver that has sent a
 * keepalive (0A 01) stays silent for CONTROL_TIMEOUT_MS. Drivers that never
 * send a keepalive (the factory protocol) are never timed out.
 *
 * The module keeps its state itself (in ERAM): passing a state pointer would
 * cost 3 bytes of the 8051's scarce internal RAM per function.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef CONTROL_H
#define CONTROL_H

#include "platform.h"

/* A driver that sends keepalives sends one at least every second. */
#define CONTROL_TIMEOUT_MS 5000u

/* What changed (return values of control_command() and control_check()) */
#define CONTROL_NONE 0u      /* nothing */
#define CONTROL_TAKEN 1u     /* a driver started controlling the panel */
#define CONTROL_RELEASED 2u  /* the driver is done (0A 00) */
#define CONTROL_HOST_GONE 3u /* USB reset, or the host deconfigured us */
#define CONTROL_SILENT 4u    /* no keepalive for CONTROL_TIMEOUT_MS */

void control_init(void);
uint8_t control_command(uint8_t group, uint8_t sub, uint16_t now);
uint8_t control_check(bool configured, uint16_t now);

#endif /* CONTROL_H */
