/*
 * test_identity.c - Unity tests for the names this firmware reports over USB
 * (config.h): they must name this project as the maker, and stay short.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <string.h>

#include "config.h"
#include "unity.h"

/* A string descriptor is 2 + 2 bytes per character. Up to 30 characters fit
 * two 32-byte packets without a third, so a control read stays at the three
 * stages the watchdog allows for (usb.c). */
#define MAX_NAME_LENGTH 30u

void setUp(void)
{
}

void tearDown(void)
{
}

static void test_manufacturer_is_this_project(void)
{
    TEST_ASSERT_EQUAL_STRING("smclcd project", USB_MANUFACTURER);
}

static void test_product_names_the_hardware_it_is_for(void)
{
    TEST_ASSERT_EQUAL_STRING("smclcd for Supermicro LCD", USB_PRODUCT);
}

static void test_usb_id_is_the_modules(void)
{
    TEST_ASSERT_EQUAL_HEX16(0x15D9u, USB_VID);
    TEST_ASSERT_EQUAL_HEX16(0x1133u, USB_PID);
}

static void test_names_fit_two_packets(void)
{
    TEST_ASSERT_LESS_OR_EQUAL(MAX_NAME_LENGTH, strlen(USB_MANUFACTURER));
    TEST_ASSERT_LESS_OR_EQUAL(MAX_NAME_LENGTH, strlen(USB_PRODUCT));
    TEST_ASSERT_LESS_OR_EQUAL(MAX_NAME_LENGTH, strlen(USB_SERIAL));
}

static void test_serial_is_the_version(void)
{
#if FW_DEV
    TEST_ASSERT_EQUAL_STRING("2.0.1-dev", USB_SERIAL);
#else
    TEST_ASSERT_EQUAL_STRING("2.0.1", USB_SERIAL);
#endif
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_manufacturer_is_this_project);
    RUN_TEST(test_product_names_the_hardware_it_is_for);
    RUN_TEST(test_usb_id_is_the_modules);
    RUN_TEST(test_names_fit_two_packets);
    RUN_TEST(test_serial_is_the_version);
    return UNITY_END();
}
