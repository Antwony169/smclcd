/*
 * fakes.h - Host-side stand-ins for the hardware modules (lcd, board,
 * backlight): each call is recorded, so the tests can check what a command
 * did.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef FAKES_H
#define FAKES_H

#include <stdbool.h>
#include <stdint.h>

#define FAKE_LOG_MAX 64

/* What the fake hardware saw, in order. */
typedef struct
{
    /* e.g. "instr 01", "data 41", "backlight 01" */
    char calls[FAKE_LOG_MAX][24];
    int count;
    uint8_t status;    /* what lcd_status() returns */
    uint8_t read_next; /* what lcd_read() returns next (then increments) */
} fake_hw_t;

extern fake_hw_t g_fake;

void fake_reset(void);
bool fake_called(const char *call);

#endif /* FAKES_H */
