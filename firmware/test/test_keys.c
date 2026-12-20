/*
 * test_keys.c - Unity tests for keys.c (debouncing and key events).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "keys.h"
#include "unity.h"

static keys_state_t g_state;
static uint8_t g_key;
static bool g_pressed;

void setUp(void)
{
    keys_init(&g_state);
}
void tearDown(void)
{
}

/* Feed the same sample @count times. */
static void feed(uint8_t pressed, unsigned int count)
{
    for (unsigned int index = 0u; index < count; index++)
    {
        keys_sample(&g_state, pressed);
    }
}

static void test_any_down_follows_the_debounced_state(void)
{
    TEST_ASSERT_FALSE(keys_any_down(&g_state));
    feed(0x10u, 2u); /* not debounced yet */
    TEST_ASSERT_FALSE(keys_any_down(&g_state));
    feed(0x10u, 1u);
    TEST_ASSERT_TRUE(keys_any_down(&g_state));
    feed(0x00u, 3u);
    TEST_ASSERT_FALSE(keys_any_down(&g_state));
}

static void test_no_event_without_a_change(void)
{
    feed(0x00u, 10u);
    TEST_ASSERT_FALSE(keys_next_event(&g_state, &g_key, &g_pressed));
}

static void test_press_counts_after_ten_milliseconds(void)
{
    feed(0x01u, 2u); /* first sample differs, one equal sample: not yet */
    TEST_ASSERT_FALSE(keys_next_event(&g_state, &g_key, &g_pressed));
    feed(0x01u, 1u); /* second equal sample: KEYS_STABLE reached */
    TEST_ASSERT_TRUE(keys_next_event(&g_state, &g_key, &g_pressed));
    TEST_ASSERT_EQUAL_UINT8(0u, g_key);
    TEST_ASSERT_TRUE(g_pressed);
    TEST_ASSERT_FALSE(keys_next_event(&g_state, &g_key, &g_pressed));
}

static void test_bounce_is_ignored(void)
{
    feed(0x02u, 1u);
    feed(0x00u, 1u);
    feed(0x02u, 1u);
    feed(0x00u, 3u);
    TEST_ASSERT_FALSE(keys_next_event(&g_state, &g_key, &g_pressed));
}

static void test_release_is_reported(void)
{
    feed(0x08u, 3u);
    TEST_ASSERT_TRUE(keys_next_event(&g_state, &g_key, &g_pressed));
    feed(0x00u, 3u);
    TEST_ASSERT_TRUE(keys_next_event(&g_state, &g_key, &g_pressed));
    TEST_ASSERT_EQUAL_UINT8(3u, g_key);
    TEST_ASSERT_FALSE(g_pressed);
}

static void test_two_keys_come_out_lowest_first(void)
{
    feed(0x30u, 3u); /* Enter (4) and Cancel (5) */
    TEST_ASSERT_TRUE(keys_next_event(&g_state, &g_key, &g_pressed));
    TEST_ASSERT_EQUAL_UINT8(4u, g_key);
    TEST_ASSERT_TRUE(keys_next_event(&g_state, &g_key, &g_pressed));
    TEST_ASSERT_EQUAL_UINT8(5u, g_key);
    TEST_ASSERT_FALSE(keys_next_event(&g_state, &g_key, &g_pressed));
}

static void test_pins_outside_the_six_keys_are_ignored(void)
{
    feed(0xC0u, 3u);
    TEST_ASSERT_FALSE(keys_next_event(&g_state, &g_key, &g_pressed));
}

static void test_forget_drops_pending_changes(void)
{
    feed(0x01u, 3u);
    keys_forget(&g_state);
    TEST_ASSERT_FALSE(keys_next_event(&g_state, &g_key, &g_pressed));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_no_event_without_a_change);
    RUN_TEST(test_press_counts_after_ten_milliseconds);
    RUN_TEST(test_bounce_is_ignored);
    RUN_TEST(test_release_is_reported);
    RUN_TEST(test_two_keys_come_out_lowest_first);
    RUN_TEST(test_pins_outside_the_six_keys_are_ignored);
    RUN_TEST(test_forget_drops_pending_changes);
    RUN_TEST(test_any_down_follows_the_debounced_state);
    return UNITY_END();
}
