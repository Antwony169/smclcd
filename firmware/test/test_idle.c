/*
 * test_idle.c - Unity tests for idle.c: the key wake-up of the idle screen
 * (backlight and LCD replaced by the fakes, the real clock and font).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <stdio.h>
#include <string.h>

#include "clock.h"
#include "config.h"
#include "fakes.h"
#include "idle.h"
#include "unity.h"

static char g_wake[24];
static char g_dim[24];

void setUp(void)
{
    fake_reset();
    clock_init();
    (void)snprintf(g_wake, sizeof(g_wake), "idle_level %02x",
                   (unsigned int)IDLE_WAKE_BRIGHTNESS);
    (void)snprintf(g_dim, sizeof(g_dim), "idle_level %02x",
                   (unsigned int)IDLE_BRIGHTNESS);
}

void tearDown(void)
{
}

/* How often @call was recorded. */
static int count(const char *call)
{
    int found = 0;

    for (int index = 0; index < g_fake.count; index++)
    {
        if (strcmp(g_fake.calls[index], call) == 0)
        {
            found++;
        }
    }
    return found;
}

static void test_key_brightens_the_idle_screen_once(void)
{
    idle_enter();
    idle_wake(100u);
    idle_wake(105u); /* still held: no second change */
    TEST_ASSERT_EQUAL_INT(1, count(g_wake));
}

static void test_dims_seven_seconds_after_the_last_key(void)
{
    idle_enter();
    idle_wake(100u);
    idle_refresh((uint16_t)(100u + IDLE_WAKE_MS - 1u));
    TEST_ASSERT_EQUAL_INT(0, count(g_dim));
    idle_refresh((uint16_t)(100u + IDLE_WAKE_MS));
    TEST_ASSERT_EQUAL_INT(1, count(g_dim));
    idle_refresh((uint16_t)(200u + IDLE_WAKE_MS)); /* once only */
    TEST_ASSERT_EQUAL_INT(1, count(g_dim));
}

static void test_holding_a_key_keeps_it_bright(void)
{
    idle_enter();
    idle_wake(100u);
    idle_wake(6000u);
    idle_refresh(8000u); /* 8 s after the press, 2 s after the last sample */
    TEST_ASSERT_EQUAL_INT(0, count(g_dim));
    idle_refresh((uint16_t)(6000u + IDLE_WAKE_MS));
    TEST_ASSERT_EQUAL_INT(1, count(g_dim));
}

static void test_keys_do_nothing_while_a_driver_has_control(void)
{
    idle_enter();
    idle_leave();
    idle_wake(100u);
    idle_refresh(20000u);
    TEST_ASSERT_EQUAL_INT(0, count(g_wake));
    TEST_ASSERT_EQUAL_INT(0, count(g_dim));
}

static void test_driver_taking_over_cancels_the_wake(void)
{
    idle_enter();
    idle_wake(100u);
    idle_leave();
    idle_refresh(20000u); /* no dimming of the driver's backlight */
    TEST_ASSERT_EQUAL_INT(0, count(g_dim));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_key_brightens_the_idle_screen_once);
    RUN_TEST(test_dims_seven_seconds_after_the_last_key);
    RUN_TEST(test_holding_a_key_keeps_it_bright);
    RUN_TEST(test_keys_do_nothing_while_a_driver_has_control);
    RUN_TEST(test_driver_taking_over_cancels_the_wake);
    return UNITY_END();
}
