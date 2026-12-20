/*
 * keys.h - Debouncing the six keys and turning changes into events.
 *
 * Hardware independent (unit-tested on the host): the caller samples the pins
 * every KEYS_SAMPLE_MS and passes a bitmap of pressed keys (bit k = key k).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef KEYS_H
#define KEYS_H

#include "platform.h"

#define KEYS_COUNT 6u
#define KEYS_MASK 0x3Fu
#define KEYS_SAMPLE_MS 5u
#define KEYS_STABLE 2u /* samples in a row before a change counts (10 ms) */

/* Debounce state of all six keys. */
typedef struct
{
    uint8_t last_sample; /* the previous sample */
    uint8_t same_count;  /* samples in a row equal to last_sample */
    uint8_t stable;      /* debounced state */
    uint8_t reported;    /* state the host has been told about */
} keys_state_t;

void keys_init(keys_state_t *state);
void keys_sample(keys_state_t *state, uint8_t pressed);
void keys_forget(keys_state_t *state);
bool keys_next_event(keys_state_t *state, uint8_t *key, bool *pressed);
bool keys_any_down(const keys_state_t *state);

#endif /* KEYS_H */
