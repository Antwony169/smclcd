/*
 * watchdog.h - The watchdog period of production builds. Included only when
 * FW_WATCHDOG is on (MISRA C:2012 rule 2.5: no unused macros in development
 * builds, which leave the watchdog off).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef WATCHDOG_H
#define WATCHDOG_H

/* WDTPRG S2..S0 = 7: 16384 x 2^7 machine cycles = 1.05 s at 24 MHz in X1
 * mode (datasheet, table 110). */
#define WDT_PERIOD_1S 0x07u

#endif /* WATCHDOG_H */
