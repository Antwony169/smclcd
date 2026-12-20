/*
 * hw.h - Pins of the Supermicro FP-LCD-M1 panel (rev 3.00) and the AT89C5131A
 * register bits this firmware uses. Only the hardware modules (board, lcd,
 * tick, usb) include it; it needs SDCC.
 *
 * Pin roles: docs/HARDWARE.md. Register bits: Atmel AT89C5131A datasheet
 * (doc 4338F), register summary and the chapters named below. Only the bits
 * this firmware uses are defined; the full registers are tabled in
 * docs/HARDWARE.md (MISRA C:2012 rule 2.5: no unused macros).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef HW_H
#define HW_H

#include <AT89C513xA.h>

/* ---- pins ---- */

/* HD44780-compatible LCD: 8-bit data bus on P0 (open drain, pulled up on the
 * board) */
#define LCD_BUS P0
#define LCD_RS P3_5
#define LCD_RW P3_6
#define LCD_E P3_7

/* Six keys on P1.0-P1.5, active low; key number k is pin P1.k. P1.7 is driven
 * low, as the factory firmware does (its purpose is not traced yet). */
#define KEY_PINS_MASK 0x3Fu
#define P1_INIT 0x7Fu

/* Backlight: 1 = on. Dimmed by software PWM on timer 1 (backlight.c). */
#define BACKLIGHT_PIN P2_0

/* The two outputs of command 04 (purpose on this board unknown) */
#define OUT_TXD_PIN P3_1
#define OUT_RXD_PIN P3_0

/* ---- clock (chapter "Clock Controller") ---- */

#define PLLEN 0x02u
#define PLOCK 0x01u
/* PLLDIV for the 24 MHz crystal (table 13): R+1 = 2, N+1 = 1, 48 MHz. */
#define PLLDIV_24MHZ 0x10u

/* ---- watchdog (chapter "Hardware Watchdog Timer") ---- */

#define WDT_KEY1 0x1Eu /* written in this order to WDTRST: start or service */
#define WDT_KEY2 0xE1u
/* WDTPRG S2..S0: the period (watchdog.h has the one production builds use) */
#define WDT_PERIOD_MASK 0x07u

/* ---- USB (chapter "USB Controller") ---- */

/* USBCON */
#define USBE 0x80u
#define DETACH 0x10u
#define CONFG 0x02u
#define FADDEN 0x01u

/* USBADDR */
#define FEN 0x80u

/* USBINT */
#define WUPCPU 0x20u
#define EORINT 0x10u
#define SPINT 0x01u

/* UEPSTAX */
#define EP_DIR 0x80u
#define STALLRQ 0x20u
#define TXRDY 0x10u
#define STLCRC 0x08u
#define RXSETUP 0x04u
#define RXOUTB0 0x02u
#define TXCMP 0x01u

/* UEPCONX values (table 90) */
#define EPCON_CONTROL 0x80u
#define EPCON_INT_IN 0x87u
#define EPCON_INT_OUT 0x83u

#endif /* HW_H */
