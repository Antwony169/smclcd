/*
 * test_clock.c - Unity tests for clock.c (time of day from the 1 ms tick).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "clock.h"
#include "unity.h"

void setUp(void)
{
    clock_init();
    clock_update(0u);
}

void tearDown(void)
{
}

static void test_unknown_until_set(void)
{
    TEST_ASSERT_FALSE(clock_valid());
    clock_update(5000u);
    TEST_ASSERT_FALSE(clock_valid());
    TEST_ASSERT_FALSE(clock_take_change());
}

static void test_set_marks_a_change_once(void)
{
    TEST_ASSERT_TRUE(clock_set(20u, 48u, 0u));
    TEST_ASSERT_TRUE(clock_valid());
    TEST_ASSERT_EQUAL_UINT8(20u, clock_hours());
    TEST_ASSERT_EQUAL_UINT8(48u, clock_minutes());
    TEST_ASSERT_TRUE(clock_take_change());
    TEST_ASSERT_FALSE(clock_take_change());
}

static void test_invalid_times_are_rejected(void)
{
    TEST_ASSERT_FALSE(clock_set(24u, 0u, 0u));
    TEST_ASSERT_FALSE(clock_set(0u, 60u, 0u));
    TEST_ASSERT_FALSE(clock_set(0u, 0u, 60u));
    TEST_ASSERT_FALSE(clock_valid());
    TEST_ASSERT_TRUE(clock_set(23u, 59u, 59u));
}

static void test_minute_changes_after_sixty_seconds(void)
{
    (void)clock_set(10u, 0u, 0u);
    (void)clock_take_change();
    clock_update(59999u);
    TEST_ASSERT_EQUAL_UINT8(0u, clock_minutes());
    TEST_ASSERT_FALSE(clock_take_change());
    clock_update(60000u);
    TEST_ASSERT_EQUAL_UINT8(1u, clock_minutes());
    TEST_ASSERT_TRUE(clock_take_change());
}

static void test_small_steps_add_up(void)
{
    (void)clock_set(10u, 0u, 59u);
    for (uint16_t now = 7u; now <= 1001u; now = (uint16_t)(now + 7u))
    {
        clock_update(now);
    }
    TEST_ASSERT_EQUAL_UINT8(1u, clock_minutes());
}

static void test_hour_and_day_roll_over(void)
{
    (void)clock_set(23u, 59u, 59u);
    clock_update(1000u);
    TEST_ASSERT_EQUAL_UINT8(0u, clock_hours());
    TEST_ASSERT_EQUAL_UINT8(0u, clock_minutes());
    (void)clock_set(9u, 59u, 59u);
    clock_update(2000u);
    TEST_ASSERT_EQUAL_UINT8(10u, clock_hours());
}

static void test_tick_wrap_is_counted(void)
{
    clock_update(65000u);
    (void)clock_set(12u, 0u, 0u);
    clock_update(65000u);
    clock_update(59464u); /* 60000 ms later, across the 16-bit wrap */
    TEST_ASSERT_EQUAL_UINT8(1u, clock_minutes());
}

static void test_a_day_of_ticks_is_a_day(void)
{
    uint16_t now = 0u;

    (void)clock_set(6u, 30u, 0u);
    for (unsigned long step = 0u; step < 86400ul; step++)
    {
        now = (uint16_t)(now + 1000u);
        clock_update(now);
    }
    TEST_ASSERT_EQUAL_UINT8(6u, clock_hours());
    TEST_ASSERT_EQUAL_UINT8(30u, clock_minutes());
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_unknown_until_set);
    RUN_TEST(test_set_marks_a_change_once);
    RUN_TEST(test_invalid_times_are_rejected);
    RUN_TEST(test_minute_changes_after_sixty_seconds);
    RUN_TEST(test_small_steps_add_up);
    RUN_TEST(test_hour_and_day_roll_over);
    RUN_TEST(test_tick_wrap_is_counted);
    RUN_TEST(test_a_day_of_ticks_is_a_day);
    return UNITY_END();
}
