/*
 * usb.h - Full-speed USB device: one HID interface with a 16-byte interrupt IN
 * endpoint (0x81) and a 16-byte interrupt OUT endpoint (0x02), as the factory
 * firmware presents it. Polled from the main loop.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef USB_H
#define USB_H

#include "platform.h"

#define USB_PACKET 16u

void usb_init(void);
void usb_poll(void);
bool usb_configured(void);
bool usb_receive(uint8_t *packet);
bool usb_can_send(void);
void usb_send(const uint8_t *packet);
void usb_detach(void);
void usb_off(void);

#endif /* USB_H */
