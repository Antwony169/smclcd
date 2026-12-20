/*
 * bigfont.h - Seven-segment digits, 3 cells wide and both lines tall, built
 * from the LCD's 8 custom characters (hardware independent, so the host unit
 * tests cover it).
 *
 * The outer cells carry the vertical segments (2 pixels wide, at the edges
 * next to the middle cell); the middle cell carries the horizontal ones (2
 * pixels thick). The middle segment g is split, the bottom row of the upper
 * cell and the top row of the lower cell, so both halves of a digit have the
 * same height. A digit is about 9 x 16 pixels, the usual seven-segment
 * proportion. Also tried side by side on the panel and turned down: 3-pixel
 * segments, with the middle bar 1+1 or 2+2 rows; they looked worse.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef BIGFONT_H
#define BIGFONT_H

#include "platform.h"

#define BIGFONT_GLYPHS 8u     /* custom characters used (all of them) */
#define BIGFONT_GLYPH_ROWS 8u /* pixel rows per character */
#define BIGFONT_WIDTH 3u      /* cells per digit */

/*
 * The custom characters are written as codes 8-15, the LCD's mirror of
 * 0-7: code 0 cannot be sent, the protocol's data strings end at a NUL.
 */
#define BIGFONT_FIRST_CODE 8u
#define BIGFONT_SPACE 0x20u

uint8_t bigfont_glyph_row(uint8_t glyph, uint8_t row);
void bigfont_digit(uint8_t digit, bool lower, uint8_t *cells);

#endif /* BIGFONT_H */
