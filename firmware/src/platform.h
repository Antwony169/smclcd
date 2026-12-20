/*
 * platform.h - Types, and SDCC's 8051 memory keywords as macros, so the
 * hardware-independent modules also compile with gcc for the host unit tests.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef PLATFORM_H
#define PLATFORM_H

#include <stdbool.h>
#include <stdint.h>

/*
 * FW_XDATA: the chip's 1 KB on-chip expanded RAM (ERAM), reached with MOVX.
 * Safe for the LCD's pins only because AUXR keeps its reset value
 * (EXTRAM = 0, 1 KB ERAM): MOVX then stays on-chip and never drives P0, P2,
 * P3.6 or P3.7, and the linker is limited to that 1 KB (--xram-size 0x400).
 * Nothing in this firmware writes AUXR.
 */
#ifdef __SDCC
#define FW_CODE __code   /* constant data in flash */
#define FW_XDATA __xdata /* buffers and queues in ERAM */
/* An interrupt handler for vector @vector (SDCC syntax). */
#define FW_INTERRUPT(vector) __interrupt(vector)
#else
#define FW_CODE
#define FW_XDATA
#define FW_INTERRUPT(vector)
#endif

#endif /* PLATFORM_H */
