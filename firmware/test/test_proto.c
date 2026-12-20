/*
 * test_proto.c - Unity tests for proto.c (commands from the host), with the
 * LCD and board replaced by fakes. Built twice: production (FW_DEV 0) and
 * development (FW_DEV 1).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "clock.h"
#include "config.h"
#include "control.h"
#include "fakes.h"
#include "proto.h"
#include "reports.h"
#include "unity.h"

static uint8_t g_packet[REPORT_LEN];
static uint8_t g_reply[REPORT_LEN];

void setUp(void)
{
    fake_reset();
    reports_init();
    proto_init();
    clock_init();
}

void tearDown(void)
{
}

/* Set g_packet's last byte so all 16 bytes sum to 0. */
static void reseal(void)
{
    unsigned int sum = 0u;

    for (unsigned int index = 0u; index < (REPORT_LEN - 1u); index++)
    {
        sum += g_packet[index];
    }
    g_packet[REPORT_LEN - 1u] = (uint8_t)(0u - sum);
}

/* A host packet: 0xBB, @group, then up to four bytes, zeros, checksum. */
static const uint8_t *packet(uint8_t group, uint8_t b2, uint8_t b3, uint8_t b4,
                             uint8_t b5)
{
    for (unsigned int index = 0u; index < REPORT_LEN; index++)
    {
        g_packet[index] = 0u;
    }
    g_packet[0] = 0xBBu;
    g_packet[1] = group;
    g_packet[2] = b2;
    g_packet[3] = b3;
    g_packet[4] = b4;
    g_packet[5] = b5;
    reseal();
    return g_packet;
}

static void test_bad_checksum_is_ignored(void)
{
    (void)packet(GRP_BACKLIGHT, 1u, 0u, 0u, 0u);
    g_packet[REPORT_LEN - 1u]++;
    (void)proto_command(g_packet, 0u);
    TEST_ASSERT_EQUAL_INT(0, g_fake.count);
}

static void test_revision_reply(void)
{
    (void)proto_command(packet(GRP_REVISION, 0u, 0u, 0u, 0u), 0u);
    TEST_ASSERT_TRUE(reports_next(g_reply));
    TEST_ASSERT_EQUAL_HEX8(GRP_REVISION, g_reply[1]);
    TEST_ASSERT_EQUAL_UINT8(FW_MAJOR, g_reply[2]);
    TEST_ASSERT_EQUAL_UINT8(FW_MINOR, g_reply[3]);
}

static void test_lcd_instruction(void)
{
    (void)proto_command(packet(GRP_LCD, SUB_INSTR, 0x01u, 0u, 0u), 0u);
    TEST_ASSERT_TRUE(fake_called("instr 01"));
}

static void test_lcd_data_stops_at_nul(void)
{
    (void)proto_command(packet(GRP_LCD, SUB_DATA, 'H', 'i', 0u), 0u);
    TEST_ASSERT_EQUAL_INT(2, g_fake.count);
    TEST_ASSERT_TRUE(fake_called("data 48"));
    TEST_ASSERT_TRUE(fake_called("data 69"));
}

static void test_lcd_data_full_packet_writes_twelve(void)
{
    (void)packet(GRP_LCD, SUB_DATA, 0u, 0u, 0u);
    for (unsigned int index = 3u; index < 15u; index++)
    {
        g_packet[index] = (uint8_t)('a' + index);
    }
    reseal();
    (void)proto_command(g_packet, 0u);
    TEST_ASSERT_EQUAL_INT(12, g_fake.count);
}

static void test_lcd_status_reply(void)
{
    g_fake.status = 0x45u;
    (void)proto_command(packet(GRP_LCD, SUB_STATUS, 0u, 0u, 0u), 0u);
    TEST_ASSERT_TRUE(reports_next(g_reply));
    TEST_ASSERT_EQUAL_HEX8(0x45u, g_reply[3]);
}

static void test_lcd_read_reply_has_twelve_bytes(void)
{
    (void)proto_command(packet(GRP_LCD, SUB_READ, 0u, 0u, 0u), 0u);
    TEST_ASSERT_TRUE(reports_next(g_reply));
    TEST_ASSERT_EQUAL_HEX8(SUB_READ, g_reply[2]);
    TEST_ASSERT_EQUAL_HEX8('A', g_reply[3]);
    TEST_ASSERT_EQUAL_HEX8('L', g_reply[14]);
}

static void test_backlight_uses_bit_zero(void)
{
    (void)proto_command(packet(GRP_BACKLIGHT, 0x03u, 0u, 0u, 0u), 0u);
    TEST_ASSERT_TRUE(fake_called("backlight 01"));
    (void)proto_command(packet(GRP_BACKLIGHT, 0x02u, 0u, 0u, 0u), 0u);
    TEST_ASSERT_TRUE(fake_called("backlight 00"));
}

static void test_brightness_takes_the_whole_byte(void)
{
    (void)proto_command(packet(GRP_BRIGHTNESS, 0x80u, 0u, 0u, 0u), 0u);
    TEST_ASSERT_TRUE(fake_called("brightness 80"));
    (void)proto_command(packet(GRP_BRIGHTNESS, 0xFFu, 0u, 0u, 0u), 0u);
    TEST_ASSERT_TRUE(fake_called("brightness ff"));
    (void)proto_command(packet(GRP_BRIGHTNESS, 0x00u, 0u, 0u, 0u), 0u);
    TEST_ASSERT_TRUE(fake_called("brightness 00"));
    TEST_ASSERT_FALSE(fake_called("backlight 00"));
}

static void test_drawing_takes_control_and_release_gives_it_back(void)
{
    TEST_ASSERT_EQUAL_UINT8(
        CONTROL_NONE, proto_command(packet(GRP_REVISION, 0u, 0u, 0u, 0u), 1u));
    TEST_ASSERT_EQUAL_UINT8(
        CONTROL_TAKEN, proto_command(packet(GRP_CLEAR, 0u, 0u, 0u, 0u), 2u));
    TEST_ASSERT_TRUE(fake_called("fill 20"));
    TEST_ASSERT_EQUAL_UINT8(
        CONTROL_RELEASED,
        proto_command(packet(GRP_CONTROL, SUB_RELEASE, 0u, 0u, 0u), 3u));
    TEST_ASSERT_TRUE(reports_next(g_reply));
    TEST_ASSERT_EQUAL_HEX8(GRP_REVISION, g_reply[1]);
    TEST_ASSERT_FALSE(reports_next(g_reply)); /* release has no reply */
}

static void test_keepalive_reply_says_whether_the_panel_was_idle(void)
{
    TEST_ASSERT_EQUAL_UINT8(
        CONTROL_TAKEN,
        proto_command(packet(GRP_CONTROL, SUB_KEEPALIVE, 0u, 0u, 0u), 1u));
    TEST_ASSERT_TRUE(reports_next(g_reply));
    TEST_ASSERT_EQUAL_HEX8(GRP_CONTROL, g_reply[1]);
    TEST_ASSERT_EQUAL_HEX8(SUB_KEEPALIVE, g_reply[2]);
    TEST_ASSERT_EQUAL_HEX8(1u, g_reply[3]);
    (void)proto_command(packet(GRP_CONTROL, SUB_KEEPALIVE, 0u, 0u, 0u), 2u);
    TEST_ASSERT_TRUE(reports_next(g_reply));
    TEST_ASSERT_EQUAL_HEX8(0u, g_reply[3]);
}

static void test_silent_keepalive_driver_is_dropped(void)
{
    (void)proto_command(packet(GRP_CONTROL, SUB_KEEPALIVE, 0u, 0u, 0u), 1u);
    TEST_ASSERT_EQUAL_UINT8(CONTROL_NONE, proto_check_host(true, 2u));
    TEST_ASSERT_EQUAL_UINT8(CONTROL_SILENT,
                            proto_check_host(true, 1u + CONTROL_TIMEOUT_MS));
}

static void test_time_sets_the_clock_without_taking_control(void)
{
    TEST_ASSERT_EQUAL_UINT8(
        CONTROL_NONE, proto_command(packet(GRP_TIME, 20u, 48u, 5u, 0u), 1u));
    TEST_ASSERT_TRUE(clock_valid());
    TEST_ASSERT_EQUAL_UINT8(20u, clock_hours());
    TEST_ASSERT_EQUAL_UINT8(48u, clock_minutes());
}

static void test_invalid_time_is_ignored(void)
{
    (void)proto_command(packet(GRP_TIME, 24u, 0u, 0u, 0u), 1u);
    TEST_ASSERT_FALSE(clock_valid());
}

static void test_outputs(void)
{
    (void)proto_command(packet(GRP_OUTPUTS, 0u, 1u, 0u, 0u), 0u);
    TEST_ASSERT_TRUE(fake_called("out_txd 01"));
    (void)proto_command(packet(GRP_OUTPUTS, 1u, 0u, 0u, 0u), 0u);
    TEST_ASSERT_TRUE(fake_called("out_rxd 00"));
}

static void test_fill_and_clear(void)
{
    (void)proto_command(packet(GRP_FILL, 0u, 0u, 0u, 0u), 0u);
    TEST_ASSERT_TRUE(fake_called("fill ff"));
    (void)proto_command(packet(GRP_CLEAR, 0u, 0u, 0u, 0u), 0u);
    TEST_ASSERT_TRUE(fake_called("fill 20"));
}

static void test_reboot(void)
{
    (void)proto_command(packet(GRP_REBOOT, 0u, 0u, 0u, 0u), 0u);
    TEST_ASSERT_TRUE(fake_called("reboot 00"));
}

static void test_bootloader_command_only_in_development_builds(void)
{
    (void)proto_command(packet(GRP_BOOTLOADER, 'B', 'O', 'O', 'T'), 0u);
#if FW_DEV
    TEST_ASSERT_TRUE(fake_called("bootloader 00"));
#else
    TEST_ASSERT_EQUAL_INT(0, g_fake.count);
#endif
}

static void test_bootloader_command_needs_the_magic(void)
{
    (void)proto_command(packet(GRP_BOOTLOADER, 'B', 'O', 'O', 'X'), 0u);
    TEST_ASSERT_FALSE(fake_called("bootloader 00"));
}

static void test_unknown_group_does_nothing(void)
{
    (void)proto_command(packet(0x42u, 0u, 0u, 0u, 0u), 0u);
    TEST_ASSERT_EQUAL_INT(0, g_fake.count);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_bad_checksum_is_ignored);
    RUN_TEST(test_revision_reply);
    RUN_TEST(test_lcd_instruction);
    RUN_TEST(test_lcd_data_stops_at_nul);
    RUN_TEST(test_lcd_data_full_packet_writes_twelve);
    RUN_TEST(test_lcd_status_reply);
    RUN_TEST(test_lcd_read_reply_has_twelve_bytes);
    RUN_TEST(test_backlight_uses_bit_zero);
    RUN_TEST(test_brightness_takes_the_whole_byte);
    RUN_TEST(test_drawing_takes_control_and_release_gives_it_back);
    RUN_TEST(test_keepalive_reply_says_whether_the_panel_was_idle);
    RUN_TEST(test_silent_keepalive_driver_is_dropped);
    RUN_TEST(test_time_sets_the_clock_without_taking_control);
    RUN_TEST(test_invalid_time_is_ignored);
    RUN_TEST(test_outputs);
    RUN_TEST(test_fill_and_clear);
    RUN_TEST(test_reboot);
    RUN_TEST(test_bootloader_command_only_in_development_builds);
    RUN_TEST(test_bootloader_command_needs_the_magic);
    RUN_TEST(test_unknown_group_does_nothing);
    return UNITY_END();
}
