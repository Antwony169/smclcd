/*
 * proto.h - The panel protocol's commands from the host (PROTOCOL.md in the
 * driver repo). Hardware independent: it calls the lcd and board modules,
 * which the host unit tests replace with fakes.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef PROTO_H
#define PROTO_H

#include "platform.h"

#define GRP_REVISION 0x01u
#define GRP_LCD 0x02u
#define GRP_KEY 0x03u
#define GRP_OUTPUTS 0x04u
#define GRP_FILL 0x05u
#define GRP_CLEAR 0x06u
#define GRP_BACKLIGHT 0x07u
#define GRP_REBOOT 0x08u
#define GRP_BRIGHTNESS 0x09u
#define GRP_CONTROL 0x0Au
#define GRP_TIME 0x0Bu
#define GRP_BOOTLOADER 0xF0u /* development builds only */

#define SUB_INSTR 0x00u
#define SUB_STATUS 0x01u
#define SUB_DATA 0x02u
#define SUB_READ 0x03u

/* Group 0A */
#define SUB_RELEASE 0x00u
#define SUB_KEEPALIVE 0x01u

void proto_init(void);
uint8_t proto_command(const uint8_t *packet, uint16_t now);
uint8_t proto_check_host(bool configured, uint16_t now);

#endif /* PROTO_H */
