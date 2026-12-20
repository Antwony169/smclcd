/*
 * idle.h - The screen while no driver controls the panel (control.h): a big
 * 24-hour clock at the idle brightness once the host has set the time,
 * blank before that (development builds: a banner). A key press brightens it
 * for a while.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef IDLE_H
#define IDLE_H

#include "platform.h"

void idle_enter(void);
void idle_leave(void);
void idle_wake(uint16_t now);
void idle_refresh(uint16_t now);

#endif /* IDLE_H */
