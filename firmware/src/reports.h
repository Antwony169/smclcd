/*
 * reports.h - Packets from the panel to the host, waiting to be sent.
 *
 * Every packet is 16 bytes: 0xAA, the group, the payload, and a checksum in
 * the last byte that makes all 16 bytes sum to 0 (PROTOCOL.md in the driver
 * repo). Hardware independent (unit-tested on the host).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef REPORTS_H
#define REPORTS_H

#include "platform.h"

#define REPORT_LEN 16u
#define REPORT_IN_ID 0xAAu  /* first byte, panel -> host */
#define REPORT_OUT_ID 0xBBu /* first byte, host -> panel */
/* Payload of a long reply, after the group and sub-command. */
#define REPORT_DATA_MAX 12u

void reports_init(void);
void reports_queue(uint8_t group, uint8_t first, uint8_t second);
void reports_queue_data(uint8_t group, uint8_t sub, const uint8_t *data,
                        uint8_t length);
void reports_log(uint8_t event, uint8_t first, uint8_t second);
bool reports_next(uint8_t *packet);
void reports_seal(uint8_t *packet);
bool reports_checksum_ok(const uint8_t *packet);

#endif /* REPORTS_H */
