/*
 * board.h - The panel's hardware outside the LCD, USB and backlight: ports,
 * the two command-04 outputs, watchdog, reboot, bootloader entry.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef BOARD_H
#define BOARD_H

#include "platform.h"

void board_init(void);
uint8_t board_keys_pressed(void);
void board_set_outputs(uint8_t which, bool value);
void board_watchdog_start(void);
void board_watchdog_service(void);
void board_reboot(void);
void board_enter_bootloader(void);

#endif /* BOARD_H */
