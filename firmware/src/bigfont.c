/*
 * bigfont.c - Seven-segment big digits (see bigfont.h).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "bigfont.h"

#define DIGITS 10u
#define ROW_FULL 0x1Fu
#define BAR_INNER_LEFT 0x03u  /* pixel columns 3-4 of a left cell */
#define BAR_INNER_RIGHT 0x18u /* pixel columns 0-1 of a right cell */

/* Glyph numbers, and their codes on the LCD */
#define G_LEFT 0u     /* left vertical (f or e) */
#define G_RIGHT 1u    /* right vertical (b or c) */
#define G_TOP 2u      /* a */
#define G_TOP_MID 3u  /* a + upper half of g */
#define G_MID_UP 4u   /* upper half of g */
#define G_BOTTOM 5u   /* d */
#define G_MID_DOWN 6u /* lower half of g + d */
#define G_MID_LOW 7u  /* lower half of g */
#define C(glyph) ((uint8_t)(BIGFONT_FIRST_CODE + (glyph)))
#define SP BIGFONT_SPACE

/**
 * bigfont_glyph_row() - One pixel row of a custom character, for loading
 * the LCD's CGRAM.
 * @glyph: 0 to BIGFONT_GLYPHS - 1.
 * @row: 0 (top) to BIGFONT_GLYPH_ROWS - 1.
 *
 * Side effects: none.
 *
 * Return: the row's 5 pixels (bit 4 leftmost), 0 for an out-of-range
 * argument.
 */
uint8_t bigfont_glyph_row(uint8_t glyph, uint8_t row)
{
    /* Pixel rows of each glyph, top to bottom; bit 4 is the leftmost column. */
    static const FW_CODE uint8_t glyphs[BIGFONT_GLYPHS][BIGFONT_GLYPH_ROWS] = {
        {BAR_INNER_LEFT, BAR_INNER_LEFT, BAR_INNER_LEFT, BAR_INNER_LEFT,
         BAR_INNER_LEFT, BAR_INNER_LEFT, BAR_INNER_LEFT, BAR_INNER_LEFT},
        {BAR_INNER_RIGHT, BAR_INNER_RIGHT, BAR_INNER_RIGHT, BAR_INNER_RIGHT,
         BAR_INNER_RIGHT, BAR_INNER_RIGHT, BAR_INNER_RIGHT, BAR_INNER_RIGHT},
        {ROW_FULL, ROW_FULL, 0u, 0u, 0u, 0u, 0u, 0u},
        {ROW_FULL, ROW_FULL, 0u, 0u, 0u, 0u, 0u, ROW_FULL},
        {0u, 0u, 0u, 0u, 0u, 0u, 0u, ROW_FULL},
        {0u, 0u, 0u, 0u, 0u, 0u, ROW_FULL, ROW_FULL},
        {ROW_FULL, 0u, 0u, 0u, 0u, 0u, ROW_FULL, ROW_FULL},
        {ROW_FULL, 0u, 0u, 0u, 0u, 0u, 0u, 0u},
    };

    if ((glyph >= BIGFONT_GLYPHS) || (row >= BIGFONT_GLYPH_ROWS))
    {
        return 0u;
    }
    return glyphs[glyph][row];
}

/**
 * bigfont_digit() - The three LCD codes of one line of a big digit.
 * @digit: 0-9; anything else gives blanks.
 * @lower: false for the upper line, true for the lower line.
 * @cells: where to store BIGFONT_WIDTH codes.
 *
 * Side effects: writes @cells.
 */
void bigfont_digit(uint8_t digit, bool lower, uint8_t *cells)
{
    /* Cells of each digit: upper line left, middle, right; then the lower line.
     */
    static const FW_CODE uint8_t digits[DIGITS][2u * BIGFONT_WIDTH] = {
        {C(G_LEFT), C(G_TOP), C(G_RIGHT), C(G_LEFT), C(G_BOTTOM), C(G_RIGHT)},
        {SP, SP, C(G_RIGHT), SP, SP, C(G_RIGHT)},
        {SP, C(G_TOP_MID), C(G_RIGHT), C(G_LEFT), C(G_MID_DOWN), SP},
        {SP, C(G_TOP_MID), C(G_RIGHT), SP, C(G_MID_DOWN), C(G_RIGHT)},
        {C(G_LEFT), C(G_MID_UP), C(G_RIGHT), SP, C(G_MID_LOW), C(G_RIGHT)},
        {C(G_LEFT), C(G_TOP_MID), SP, SP, C(G_MID_DOWN), C(G_RIGHT)},
        {C(G_LEFT), C(G_TOP_MID), SP, C(G_LEFT), C(G_MID_DOWN), C(G_RIGHT)},
        {SP, C(G_TOP), C(G_RIGHT), SP, SP, C(G_RIGHT)},
        {C(G_LEFT), C(G_TOP_MID), C(G_RIGHT), C(G_LEFT), C(G_MID_DOWN),
         C(G_RIGHT)},
        {C(G_LEFT), C(G_TOP_MID), C(G_RIGHT), SP, C(G_MID_DOWN), C(G_RIGHT)},
    };
    uint8_t index;
    uint8_t first = 0u;

    if (lower)
    {
        first = BIGFONT_WIDTH;
    }
    for (index = 0u; index < BIGFONT_WIDTH; index++)
    {
        cells[index] = SP;
        if (digit < DIGITS)
        {
            cells[index] = digits[digit][first + index];
        }
    }
}
