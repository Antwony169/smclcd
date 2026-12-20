/*-
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Copyright (c) 2026 Tony Bowers <tony@bowerssystems.net>
 *
 * LCDd driver for the Supermicro USB character LCD (USB 15d9:1133).
 * See smclcd.c for the license text.
 */

#ifndef SMCLCD_H
#define SMCLCD_H

#include "lcd.h"

MODULE_EXPORT int  smclcd_init(Driver *drvthis);
MODULE_EXPORT void smclcd_close(Driver *drvthis);
MODULE_EXPORT int  smclcd_width(Driver *drvthis);
MODULE_EXPORT int  smclcd_height(Driver *drvthis);
MODULE_EXPORT int  smclcd_cellwidth(Driver *drvthis);
MODULE_EXPORT int  smclcd_cellheight(Driver *drvthis);
MODULE_EXPORT void smclcd_clear(Driver *drvthis);
MODULE_EXPORT void smclcd_flush(Driver *drvthis);
MODULE_EXPORT void smclcd_string(Driver *drvthis, int x, int y, const char string[]);
MODULE_EXPORT void smclcd_chr(Driver *drvthis, int x, int y, char c);
MODULE_EXPORT void smclcd_set_char(Driver *drvthis, int n, unsigned char *dat);
MODULE_EXPORT int  smclcd_get_free_chars(Driver *drvthis);
MODULE_EXPORT void smclcd_vbar(Driver *drvthis, int x, int y, int len, int promille, int options);
MODULE_EXPORT void smclcd_hbar(Driver *drvthis, int x, int y, int len, int promille, int options);
MODULE_EXPORT void smclcd_num(Driver *drvthis, int x, int num);
MODULE_EXPORT int  smclcd_icon(Driver *drvthis, int x, int y, int icon);
MODULE_EXPORT void smclcd_cursor(Driver *drvthis, int x, int y, int type);
MODULE_EXPORT void smclcd_backlight(Driver *drvthis, int on);
MODULE_EXPORT int  smclcd_get_brightness(Driver *drvthis, int state);
MODULE_EXPORT void smclcd_set_brightness(Driver *drvthis, int state, int promille);
MODULE_EXPORT const char *smclcd_get_key(Driver *drvthis);
MODULE_EXPORT const char *smclcd_get_info(Driver *drvthis);

#endif
