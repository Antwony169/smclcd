/*
 * test_reports.c - Unity tests for reports.c (packets to the host).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "config.h" /* FW_LOG, as reports.c sees it */
#include "log.h"
#include "reports.h"
#include "unity.h"

static uint8_t g_packet[REPORT_LEN];

void setUp(void)
{
    reports_init();
}
void tearDown(void)
{
}

/* Sum of all bytes of a packet, modulo 256. */
static uint8_t packet_sum(const uint8_t *packet)
{
    unsigned int sum = 0u;

    for (unsigned int index = 0u; index < REPORT_LEN; index++)
    {
        sum += packet[index];
    }
    return (uint8_t)sum;
}

static void test_empty_queue_has_nothing(void)
{
    TEST_ASSERT_FALSE(reports_next(g_packet));
}

static void test_short_report_is_sealed(void)
{
    reports_queue(0x01u, 2u, 0u);
    TEST_ASSERT_TRUE(reports_next(g_packet));
    TEST_ASSERT_EQUAL_HEX8(0xAAu, g_packet[0]);
    TEST_ASSERT_EQUAL_HEX8(0x01u, g_packet[1]);
    TEST_ASSERT_EQUAL_HEX8(0x02u, g_packet[2]);
    TEST_ASSERT_EQUAL_HEX8(0x00u, packet_sum(g_packet));
    TEST_ASSERT_FALSE(reports_next(g_packet));
}

static void test_reports_come_out_in_order(void)
{
    reports_queue(0x03u, 0u, 1u);
    reports_queue(0x03u, 0u, 0u);
    TEST_ASSERT_TRUE(reports_next(g_packet));
    TEST_ASSERT_EQUAL_HEX8(1u, g_packet[3]);
    TEST_ASSERT_TRUE(reports_next(g_packet));
    TEST_ASSERT_EQUAL_HEX8(0u, g_packet[3]);
}

static void test_full_queue_drops_the_newest(void)
{
    for (uint8_t key = 0u; key < 10u; key++)
    {
        reports_queue(0x03u, key, 1u);
    }
    for (uint8_t key = 0u; key < 8u; key++)
    {
        TEST_ASSERT_TRUE(reports_next(g_packet));
        TEST_ASSERT_EQUAL_UINT8(key, g_packet[2]);
    }
#if FW_LOG
    /* No more key packets: only the drop log entries */
    while (reports_next(g_packet))
    {
        TEST_ASSERT_EQUAL_HEX8(REPORT_GROUP_LOG, g_packet[1]);
    }
#else
    TEST_ASSERT_FALSE(reports_next(g_packet));
#endif
}

static void test_long_reply_goes_first(void)
{
    const uint8_t data[12] = {'H', 'e', 'l', 'l', 'o', 0, 0, 0, 0, 0, 0, '!'};

    reports_queue(0x03u, 1u, 1u);
    reports_queue_data(0x02u, 0x03u, data, 12u);
    TEST_ASSERT_TRUE(reports_next(g_packet));
    TEST_ASSERT_EQUAL_HEX8(0x02u, g_packet[1]);
    TEST_ASSERT_EQUAL_HEX8(0x03u, g_packet[2]);
    TEST_ASSERT_EQUAL_MEMORY(data, &g_packet[3], 12u);
    TEST_ASSERT_EQUAL_HEX8(0x00u, packet_sum(g_packet));
    TEST_ASSERT_TRUE(reports_next(g_packet));
    TEST_ASSERT_EQUAL_HEX8(0x03u, g_packet[1]);
}

static void test_long_reply_is_cut_to_twelve_bytes(void)
{
    const uint8_t data[14] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14};

    reports_queue_data(0x02u, 0x03u, data, 14u);
    TEST_ASSERT_TRUE(reports_next(g_packet));
    TEST_ASSERT_EQUAL_UINT8(12u, g_packet[14]);
    TEST_ASSERT_EQUAL_HEX8(0x00u, packet_sum(g_packet));
}

static void test_checksum_ok_accepts_a_valid_packet(void)
{
    uint8_t packet[REPORT_LEN] = {0xBBu, 0x07u, 0x01u};

    packet[REPORT_LEN - 1u] = (uint8_t)(0u - (0xBBu + 0x07u + 0x01u));
    TEST_ASSERT_TRUE(reports_checksum_ok(packet));
}

static void test_checksum_ok_rejects_bad_sum_and_wrong_id(void)
{
    uint8_t packet[REPORT_LEN] = {0xBBu, 0x07u, 0x01u};

    TEST_ASSERT_FALSE(reports_checksum_ok(packet));
    packet[0] = 0xAAu;
    packet[REPORT_LEN - 1u] = (uint8_t)(0u - (0xAAu + 0x07u + 0x01u));
    TEST_ASSERT_FALSE(reports_checksum_ok(packet));
}

static void test_log_entries_only_in_development_builds(void)
{
    reports_log(0x02u, 0x11u, 0x22u);
#if FW_LOG
    TEST_ASSERT_TRUE(reports_next(g_packet));
    TEST_ASSERT_EQUAL_HEX8(REPORT_GROUP_LOG, g_packet[1]);
    TEST_ASSERT_EQUAL_HEX8(0x02u, g_packet[2]);
    TEST_ASSERT_EQUAL_HEX8(0x11u, g_packet[3]);
    TEST_ASSERT_EQUAL_HEX8(0x22u, g_packet[4]);
#else
    TEST_ASSERT_FALSE(reports_next(g_packet));
#endif
}

static void test_log_entries_come_after_replies(void)
{
    reports_log(0x02u, 0u, 0u);
    reports_queue(0x01u, 2u, 0u);
    TEST_ASSERT_TRUE(reports_next(g_packet));
    TEST_ASSERT_EQUAL_HEX8(0x01u, g_packet[1]);
}

static void test_dropped_reply_is_logged(void)
{
    for (uint8_t key = 0u; key < 9u; key++)
    {
        reports_queue(0x03u, key, 1u);
    }
    for (uint8_t count = 0u; count < 8u; count++)
    {
        TEST_ASSERT_TRUE(reports_next(g_packet));
    }
#if FW_LOG
    TEST_ASSERT_TRUE(reports_next(g_packet));
    TEST_ASSERT_EQUAL_HEX8(REPORT_GROUP_LOG, g_packet[1]);
    TEST_ASSERT_EQUAL_HEX8(LOG_REPLY_DROPPED, g_packet[2]);
    TEST_ASSERT_EQUAL_HEX8(0x03u, g_packet[3]);
    TEST_ASSERT_EQUAL_HEX8(8u, g_packet[4]);
#endif
    TEST_ASSERT_FALSE(reports_next(g_packet));
}

static void test_lost_log_entries_are_counted(void)
{
#if FW_LOG
    for (uint8_t event = 1u; event <= 6u; event++)
    {
        reports_log(event, 0u, 0u); /* 4 fit, 2 are lost */
    }
    for (uint8_t count = 0u; count < 4u; count++)
    {
        TEST_ASSERT_TRUE(reports_next(g_packet));
    }
    reports_log(0x09u, 0u, 0u);
    TEST_ASSERT_TRUE(reports_next(g_packet));
    TEST_ASSERT_EQUAL_HEX8(LOG_LOG_DROPPED, g_packet[2]);
    TEST_ASSERT_EQUAL_UINT8(2u, g_packet[3]);
    TEST_ASSERT_TRUE(reports_next(g_packet));
    TEST_ASSERT_EQUAL_HEX8(0x09u, g_packet[2]);
#else
    TEST_PASS_MESSAGE("no event log in production builds");
#endif
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_empty_queue_has_nothing);
    RUN_TEST(test_short_report_is_sealed);
    RUN_TEST(test_reports_come_out_in_order);
    RUN_TEST(test_full_queue_drops_the_newest);
    RUN_TEST(test_long_reply_goes_first);
    RUN_TEST(test_long_reply_is_cut_to_twelve_bytes);
    RUN_TEST(test_checksum_ok_accepts_a_valid_packet);
    RUN_TEST(test_checksum_ok_rejects_bad_sum_and_wrong_id);
    RUN_TEST(test_log_entries_only_in_development_builds);
    RUN_TEST(test_log_entries_come_after_replies);
    RUN_TEST(test_dropped_reply_is_logged);
    RUN_TEST(test_lost_log_entries_are_counted);
    return UNITY_END();
}
