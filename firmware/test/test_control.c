/*
 * test_control.c - Unity tests for control.c (is a driver controlling the
 * panel?). The state is internal, so the tests check it by behaviour: a
 * drawing command returns CONTROL_TAKEN only while the panel is idle.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "control.h"
#include "proto.h"
#include "unity.h"

void setUp(void)
{
    control_init();
}

void tearDown(void)
{
}

/* Whether the panel is idle: a drawing command would take control. Leaves
 * it controlled (by a driver without keepalives). */
static bool was_idle(uint16_t now)
{
    return control_command(GRP_CLEAR, 0u, now) == CONTROL_TAKEN;
}

static void test_starts_idle(void)
{
    TEST_ASSERT_EQUAL_UINT8(CONTROL_NONE, control_check(true, 60000u));
    TEST_ASSERT_TRUE(was_idle(1u));
}

static void test_revision_request_does_not_take_control(void)
{
    TEST_ASSERT_EQUAL_UINT8(CONTROL_NONE,
                            control_command(GRP_REVISION, 0u, 1u));
    TEST_ASSERT_TRUE(was_idle(2u));
}

static void test_setting_the_time_does_not_take_control(void)
{
    TEST_ASSERT_EQUAL_UINT8(CONTROL_NONE, control_command(GRP_TIME, 12u, 1u));
    TEST_ASSERT_TRUE(was_idle(2u));
}

static void test_first_drawing_command_takes_control_once(void)
{
    TEST_ASSERT_EQUAL_UINT8(CONTROL_TAKEN, control_command(GRP_CLEAR, 0u, 1u));
    TEST_ASSERT_EQUAL_UINT8(CONTROL_NONE,
                            control_command(GRP_LCD, SUB_DATA, 2u));
}

static void test_release_goes_idle(void)
{
    (void)control_command(GRP_CLEAR, 0u, 1u);
    TEST_ASSERT_EQUAL_UINT8(CONTROL_RELEASED,
                            control_command(GRP_CONTROL, SUB_RELEASE, 2u));
    TEST_ASSERT_TRUE(was_idle(3u));
}

static void test_release_while_idle_changes_nothing(void)
{
    TEST_ASSERT_EQUAL_UINT8(CONTROL_NONE,
                            control_command(GRP_CONTROL, SUB_RELEASE, 2u));
}

static void test_host_gone_goes_idle(void)
{
    (void)control_command(GRP_CLEAR, 0u, 1u);
    TEST_ASSERT_EQUAL_UINT8(CONTROL_NONE, control_check(true, 2u));
    TEST_ASSERT_EQUAL_UINT8(CONTROL_HOST_GONE, control_check(false, 3u));
    TEST_ASSERT_EQUAL_UINT8(CONTROL_NONE, control_check(false, 4u));
    TEST_ASSERT_TRUE(was_idle(5u));
}

static void test_driver_without_keepalive_is_never_timed_out(void)
{
    (void)control_command(GRP_CLEAR, 0u, 1u);
    TEST_ASSERT_EQUAL_UINT8(CONTROL_NONE, control_check(true, 60000u));
    TEST_ASSERT_FALSE(was_idle(60001u));
}

static void test_keepalive_takes_control_and_arms_the_timeout(void)
{
    TEST_ASSERT_EQUAL_UINT8(CONTROL_TAKEN,
                            control_command(GRP_CONTROL, SUB_KEEPALIVE, 1000u));
    TEST_ASSERT_EQUAL_UINT8(
        CONTROL_NONE, control_check(true, 1000u + CONTROL_TIMEOUT_MS - 1u));
    TEST_ASSERT_EQUAL_UINT8(CONTROL_SILENT,
                            control_check(true, 1000u + CONTROL_TIMEOUT_MS));
    /* The next driver starts unwatched: no keepalive, no timeout. */
    TEST_ASSERT_TRUE(was_idle(7000u));
    TEST_ASSERT_EQUAL_UINT8(CONTROL_NONE, control_check(true, 30000u));
}

static void test_any_command_keeps_a_watched_driver_alive(void)
{
    (void)control_command(GRP_CONTROL, SUB_KEEPALIVE, 1000u);
    (void)control_command(GRP_LCD, SUB_DATA, 5000u);
    TEST_ASSERT_EQUAL_UINT8(CONTROL_NONE, control_check(true, 9999u));
    TEST_ASSERT_EQUAL_UINT8(CONTROL_SILENT, control_check(true, 10000u));
}

static void test_timeout_works_across_the_tick_wrap(void)
{
    (void)control_command(GRP_CONTROL, SUB_KEEPALIVE, 65000u);
    TEST_ASSERT_EQUAL_UINT8(CONTROL_NONE, control_check(true, 1000u));
    TEST_ASSERT_EQUAL_UINT8(CONTROL_SILENT, control_check(true, 4464u));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_starts_idle);
    RUN_TEST(test_revision_request_does_not_take_control);
    RUN_TEST(test_setting_the_time_does_not_take_control);
    RUN_TEST(test_first_drawing_command_takes_control_once);
    RUN_TEST(test_release_goes_idle);
    RUN_TEST(test_release_while_idle_changes_nothing);
    RUN_TEST(test_host_gone_goes_idle);
    RUN_TEST(test_driver_without_keepalive_is_never_timed_out);
    RUN_TEST(test_keepalive_takes_control_and_arms_the_timeout);
    RUN_TEST(test_any_command_keeps_a_watched_driver_alive);
    RUN_TEST(test_timeout_works_across_the_tick_wrap);
    return UNITY_END();
}
