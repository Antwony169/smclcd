/*
 * keys.c - Debouncing the six keys and turning changes into events.
 *
 * A change in the sampled pins counts once it has been seen KEYS_STABLE
 * samples in a row (10 ms at one sample every 5 ms, as the factory
 * firmware's debounce). Events come out one key at a time, lowest key first.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "keys.h"

/**
 * keys_init() - Start with no key pressed and nothing to report.
 * @state: the debounce state.
 *
 * Side effects: writes @state.
 */
void keys_init(keys_state_t *state)
{
    state->last_sample = 0u;
    state->same_count = 0u;
    state->stable = 0u;
    state->reported = 0u;
}

/**
 * keys_sample() - Feed one sample of the pins.
 * @state: the debounce state.
 * @pressed: bitmap of keys that read as pressed (bit k = key k).
 *
 * Side effects: updates @state; the debounced state changes after
 * KEYS_STABLE equal samples.
 */
void keys_sample(keys_state_t *state, uint8_t pressed)
{
    uint8_t sample = (uint8_t)(pressed & KEYS_MASK);

    if (sample != state->last_sample)
    {
        state->last_sample = sample;
        state->same_count = 0u;
        return;
    }
    if (state->same_count >= KEYS_STABLE)
    {
        return;
    }
    state->same_count++;
    if (state->same_count == KEYS_STABLE)
    {
        state->stable = sample;
    }
}

/**
 * keys_forget() - Treat the current state as reported (nobody to tell).
 * @state: the debounce state.
 *
 * Side effects: writes @state->reported.
 */
void keys_forget(keys_state_t *state)
{
    state->reported = state->stable;
}

/**
 * keys_next_event() - Take the next unreported change, lowest key first.
 * @state: the debounce state.
 * @key: set to the key number (0 Up, 1 Right, 2 Left, 3 Down, 4 Enter,
 *       5 Cancel).
 * @pressed: set to true for a press, false for a release.
 *
 * Side effects: marks that key's change as reported.
 *
 * Return: true if there was a change.
 */
bool keys_next_event(keys_state_t *state, uint8_t *key, bool *pressed)
{
    uint8_t changed = (uint8_t)(state->stable ^ state->reported);
    uint8_t index;
    uint8_t bit;

    for (index = 0u; index < KEYS_COUNT; index++)
    {
        bit = (uint8_t)(1u << index);
        if ((changed & bit) != 0u)
        {
            *key = index;
            *pressed = ((state->stable & bit) != 0u);
            state->reported ^= bit;
            return true;
        }
    }
    return false;
}

/**
 * keys_any_down() - Whether any key is down (debounced).
 * @state: the debounce state.
 *
 * Side effects: none.
 *
 * Return: true while at least one key is held.
 */
bool keys_any_down(const keys_state_t *state)
{
    return state->stable != 0u;
}
