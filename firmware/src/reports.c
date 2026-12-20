/*
 * reports.c - Packets from the panel to the host, waiting to be sent.
 *
 * Three sources, sent in this order of priority: one long reply (an LCD
 * read), short replies and key events (in order), and, in development
 * builds, event log entries. When a queue is full the newest entry is
 * dropped: the host is not reading.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "reports.h"
#include "config.h"
#include "log.h"

#define SHORT_QUEUE_LEN 8u
/* One queued short packet: group and three payload bytes. */
typedef struct
{
    uint8_t group;
    uint8_t first;
    uint8_t second;
    uint8_t third;
} short_report_t;

/* A ring of short packets. */
typedef struct
{
    short_report_t entry[SHORT_QUEUE_LEN];
    uint8_t head;
    uint8_t count;
} short_queue_t;

static FW_XDATA short_queue_t g_replies;
static FW_XDATA uint8_t g_long[REPORT_LEN];
static bool g_long_pending;
#if FW_LOG
static FW_XDATA short_queue_t g_log;
static uint8_t g_log_dropped; /* log entries lost while the queue was full */
#endif

#if FW_LOG
static bool log_put(uint8_t event, uint8_t first, uint8_t second);
#endif
static bool queue_put(FW_XDATA short_queue_t *queue, uint8_t capacity,
                      const short_report_t *report);
static bool queue_take(FW_XDATA short_queue_t *queue, uint8_t capacity,
                       uint8_t *packet);
static void clear_packet(uint8_t *packet);

/**
 * reports_init() - Empty all queues.
 *
 * Side effects: resets the module's queues.
 */
void reports_init(void)
{
    g_replies.head = 0u;
    g_replies.count = 0u;
    g_long_pending = false;
#if FW_LOG
    g_log.head = 0u;
    g_log.count = 0u;
    g_log_dropped = 0u;
#endif
}

/**
 * reports_queue() - Queue a short packet: group plus two payload bytes.
 * @group: the packet's group (byte 1).
 * @first: byte 2.
 * @second: byte 3.
 *
 * Side effects: adds to the reply queue; if it is full, the packet is dropped
 * and LOG_REPLY_DROPPED logged.
 */
void reports_queue(uint8_t group, uint8_t first, uint8_t second)
{
    /* static in ERAM: a local here would take internal RAM for good (SDCC
     * cannot overlay the locals of a function that calls others) */
    static FW_XDATA short_report_t report;

    report.group = group;
    report.first = first;
    report.second = second;
    report.third = 0u;
#if FW_LOG
    if (!queue_put(&g_replies, SHORT_QUEUE_LEN, &report))
    {
        LOG_EVENT(LOG_REPLY_DROPPED, group, first);
    }
#else
    /* No event log in production builds: a dropped packet is just dropped. */
    (void)queue_put(&g_replies, SHORT_QUEUE_LEN, &report);
#endif
}

/**
 * reports_queue_data() - Set the long reply: group, sub-command, data bytes.
 * @group: byte 1.
 * @sub: byte 2.
 * @data: payload, copied into bytes 3 and on.
 * @length: payload bytes, at most REPORT_DATA_MAX (more are cut off).
 *
 * Side effects: fills the long-reply slot unless a long reply is pending.
 */
void reports_queue_data(uint8_t group, uint8_t sub, const uint8_t *data,
                        uint8_t length)
{
    uint8_t index;

    if (g_long_pending)
    {
        return; /* the host has not read the previous one */
    }
    clear_packet(g_long);
    g_long[1] = group;
    g_long[2] = sub;
    for (index = 0u; (index < length) && (index < REPORT_DATA_MAX); index++)
    {
        g_long[3u + index] = data[index];
    }
    g_long_pending = true;
}

/**
 * reports_log() - Queue an event log entry (development builds only).
 * @event: event code (log.h).
 * @first: first detail byte.
 * @second: second detail byte.
 *
 * Entries that do not fit are counted; once there is room again, a
 * LOG_LOG_DROPPED entry with the count goes first.
 *
 * Side effects: adds to the log queue; does nothing in production builds.
 */
void reports_log(uint8_t event, uint8_t first, uint8_t second)
{
#if FW_LOG
    if ((g_log_dropped != 0u) && log_put(LOG_LOG_DROPPED, g_log_dropped, 0u))
    {
        g_log_dropped = 0u;
    }
    if (!log_put(event, first, second) && (g_log_dropped < 0xFFu))
    {
        g_log_dropped++;
    }
#else
    (void)event;
    (void)first;
    (void)second;
#endif
}

/**
 * reports_next() - Take the next packet to send, sealed and ready.
 * @packet: buffer of REPORT_LEN bytes for it.
 *
 * Side effects: removes the packet from its queue.
 *
 * Return: true if a packet was written to @packet.
 */
bool reports_next(uint8_t *packet)
{
    uint8_t index;

    if (g_long_pending)
    {
        for (index = 0u; index < REPORT_LEN; index++)
        {
            packet[index] = g_long[index];
        }
        g_long_pending = false;
        reports_seal(packet);
        return true;
    }
    if (queue_take(&g_replies, SHORT_QUEUE_LEN, packet))
    {
        return true;
    }
#if FW_LOG
    return queue_take(&g_log, LOG_QUEUE_LEN, packet);
#else
    return false;
#endif
}

/**
 * reports_seal() - Set the first byte and the checksum of a packet.
 * @packet: REPORT_LEN bytes; bytes 1-14 already filled.
 *
 * Side effects: writes @packet[0] and @packet[15].
 */
void reports_seal(uint8_t *packet)
{
    uint8_t index;
    uint8_t sum = 0u;

    packet[0] = REPORT_IN_ID;
    for (index = 0u; index < (REPORT_LEN - 1u); index++)
    {
        sum = (uint8_t)(sum + packet[index]);
    }
    packet[REPORT_LEN - 1u] = (uint8_t)(0u - sum);
}

/**
 * reports_checksum_ok() - Check a packet from the host.
 * @packet: REPORT_LEN bytes.
 *
 * Side effects: none.
 *
 * Return: true if it starts with REPORT_OUT_ID and its bytes sum to 0.
 */
bool reports_checksum_ok(const uint8_t *packet)
{
    uint8_t index;
    uint8_t sum = 0u;

    if (packet[0] != REPORT_OUT_ID)
    {
        return false;
    }
    for (index = 0u; index < REPORT_LEN; index++)
    {
        sum = (uint8_t)(sum + packet[index]);
    }
    return (sum == 0u);
}

#if FW_LOG
/**
 * log_put() - Append one entry to the log queue.
 * @event: event code.
 * @first: first detail byte.
 * @second: second detail byte.
 *
 * Side effects: changes the log queue.
 *
 * Return: false if the queue was full (nothing added).
 */
static bool log_put(uint8_t event, uint8_t first, uint8_t second)
{
    /* static in ERAM: a local here would take internal RAM for good (SDCC
     * cannot overlay the locals of a function that calls others) */
    static FW_XDATA short_report_t report;

    report.group = REPORT_GROUP_LOG;
    report.first = event;
    report.second = first;
    report.third = second;
    return queue_put(&g_log, LOG_QUEUE_LEN, &report);
}
#endif

/**
 * queue_put() - Append a short packet to a ring, unless it is full.
 * @queue: the ring.
 * @capacity: its number of entries.
 * @report: the packet's group and payload bytes (copied).
 *
 * Side effects: changes @queue.
 *
 * Return: false if the ring was full (nothing added).
 */
static bool queue_put(FW_XDATA short_queue_t *queue, uint8_t capacity,
                      const short_report_t *report)
{
    uint8_t slot;

    if (queue->count >= capacity)
    {
        return false;
    }
    slot = (uint8_t)((queue->head + queue->count) % capacity);
    queue->entry[slot] = *report;
    queue->count++;
    return true;
}

/**
 * queue_take() - Remove the oldest short packet from a ring, as a sealed
 * packet.
 * @queue: the ring.
 * @capacity: its number of entries.
 * @packet: buffer of REPORT_LEN bytes.
 *
 * Side effects: changes @queue; writes @packet.
 *
 * Return: true if there was one.
 */
static bool queue_take(FW_XDATA short_queue_t *queue, uint8_t capacity,
                       uint8_t *packet)
{
    if (queue->count == 0u)
    {
        return false;
    }
    clear_packet(packet);
    packet[1] = queue->entry[queue->head].group;
    packet[2] = queue->entry[queue->head].first;
    packet[3] = queue->entry[queue->head].second;
    packet[4] = queue->entry[queue->head].third;
    queue->head = (uint8_t)((queue->head + 1u) % capacity);
    queue->count--;
    reports_seal(packet);
    return true;
}

/**
 * clear_packet() - Set all REPORT_LEN bytes of a packet to 0.
 * @packet: the buffer.
 *
 * Side effects: writes @packet.
 */
static void clear_packet(uint8_t *packet)
{
    uint8_t index;

    for (index = 0u; index < REPORT_LEN; index++)
    {
        packet[index] = 0u;
    }
}
