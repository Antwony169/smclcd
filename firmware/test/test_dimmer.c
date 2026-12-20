/*
 * test_dimmer.c - Unity tests for dimmer.c (brightness level to timer
 * phases).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "dimmer.h"
#include "unity.h"

static dimmer_plan_t g_plan;

void setUp(void)
{
    g_plan.mode = 0xEEu;
    g_plan.on_counts = 0xEEEEu;
    g_plan.off_counts = 0xEEEEu;
}

void tearDown(void)
{
}

static void test_switched_off_is_dark_at_any_level(void)
{
    dimmer_plan(false, 128u, &g_plan);
    TEST_ASSERT_EQUAL_UINT8(DIMMER_DARK, g_plan.mode);
    dimmer_plan(false, DIMMER_LEVEL_MAX, &g_plan);
    TEST_ASSERT_EQUAL_UINT8(DIMMER_DARK, g_plan.mode);
    TEST_ASSERT_EQUAL_UINT16(0u, g_plan.on_counts);
    TEST_ASSERT_EQUAL_UINT16(0u, g_plan.off_counts);
}

static void test_level_zero_is_dark(void)
{
    dimmer_plan(true, 0u, &g_plan);
    TEST_ASSERT_EQUAL_UINT8(DIMMER_DARK, g_plan.mode);
}

static void test_full_level_is_steady_on(void)
{
    dimmer_plan(true, DIMMER_LEVEL_MAX, &g_plan);
    TEST_ASSERT_EQUAL_UINT8(DIMMER_FULL, g_plan.mode);
    TEST_ASSERT_EQUAL_UINT16(0u, g_plan.on_counts);
}

static void test_middle_level_splits_the_period(void)
{
    dimmer_plan(true, 128u, &g_plan);
    TEST_ASSERT_EQUAL_UINT8(DIMMER_PWM, g_plan.mode);
    TEST_ASSERT_EQUAL_UINT16(1024u, g_plan.on_counts);
    TEST_ASSERT_EQUAL_UINT16(1016u, g_plan.off_counts);
    TEST_ASSERT_EQUAL_UINT16(DIMMER_PERIOD,
                             g_plan.on_counts + g_plan.off_counts);
}

static void test_low_levels_get_the_minimum_on_phase(void)
{
    dimmer_plan(true, 1u, &g_plan);
    TEST_ASSERT_EQUAL_UINT8(DIMMER_PWM, g_plan.mode);
    TEST_ASSERT_EQUAL_UINT16(DIMMER_MIN_PHASE, g_plan.on_counts);
    TEST_ASSERT_EQUAL_UINT16(DIMMER_PERIOD - 8u, g_plan.off_counts);
    dimmer_plan(true, 5u, &g_plan);
    TEST_ASSERT_EQUAL_UINT16(DIMMER_MIN_PHASE, g_plan.on_counts);
    dimmer_plan(true, 6u, &g_plan);
    TEST_ASSERT_EQUAL_UINT16(48u, g_plan.on_counts);
}

static void test_high_levels_get_the_minimum_off_phase(void)
{
    dimmer_plan(true, 254u, &g_plan);
    TEST_ASSERT_EQUAL_UINT8(DIMMER_PWM, g_plan.mode);
    TEST_ASSERT_EQUAL_UINT16(2032u, g_plan.on_counts);
    TEST_ASSERT_EQUAL_UINT16(DIMMER_MIN_PHASE, g_plan.off_counts);
}

static void test_every_pwm_level_has_phases_in_range(void)
{
    for (unsigned int level = 1u; level < DIMMER_LEVEL_MAX; level++)
    {
        dimmer_plan(true, (uint8_t)level, &g_plan);
        TEST_ASSERT_EQUAL_UINT8(DIMMER_PWM, g_plan.mode);
        TEST_ASSERT_TRUE(g_plan.on_counts >= DIMMER_MIN_PHASE);
        TEST_ASSERT_TRUE(g_plan.off_counts >= DIMMER_MIN_PHASE);
        TEST_ASSERT_TRUE(g_plan.on_counts <= DIMMER_PERIOD);
        TEST_ASSERT_TRUE(g_plan.off_counts <= DIMMER_PERIOD);
    }
}

static void test_reload_overflows_after_the_phase(void)
{
    TEST_ASSERT_EQUAL_HEX16(0xFFD8u, dimmer_reload(40u));
    TEST_ASSERT_EQUAL_HEX16(0xF808u, dimmer_reload(2040u));
    TEST_ASSERT_EQUAL_HEX16(0xFFFFu, dimmer_reload(1u));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_switched_off_is_dark_at_any_level);
    RUN_TEST(test_level_zero_is_dark);
    RUN_TEST(test_full_level_is_steady_on);
    RUN_TEST(test_middle_level_splits_the_period);
    RUN_TEST(test_low_levels_get_the_minimum_on_phase);
    RUN_TEST(test_high_levels_get_the_minimum_off_phase);
    RUN_TEST(test_every_pwm_level_has_phases_in_range);
    RUN_TEST(test_reload_overflows_after_the_phase);
    return UNITY_END();
}
