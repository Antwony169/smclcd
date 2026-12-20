/*
 * test_bigfont.c - Unity tests for bigfont.c: each digit is drawn into a
 * pixel grid (3 cells x 2 lines, 15 x 16 pixels) and every segment is
 * checked against the seven-segment truth table.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <stdio.h>
#include <string.h>

#include "bigfont.h"
#include "unity.h"

#define WIDTH (BIGFONT_WIDTH * 5u)
#define HEIGHT (2u * BIGFONT_GLYPH_ROWS)

static bool g_pixels[HEIGHT][WIDTH];

void setUp(void)
{
    memset(g_pixels, 0, sizeof(g_pixels));
}

void tearDown(void)
{
}

/* Draw one cell (a space or a custom character code) at column @cell of
 * line @line. */
static void draw_cell(uint8_t code, unsigned int cell, unsigned int line)
{
    if (code == BIGFONT_SPACE)
    {
        return;
    }
    TEST_ASSERT_TRUE(code >= BIGFONT_FIRST_CODE);
    for (unsigned int row = 0u; row < BIGFONT_GLYPH_ROWS; row++)
    {
        uint8_t bits = bigfont_glyph_row((uint8_t)(code - BIGFONT_FIRST_CODE),
                                         (uint8_t)row);
        for (unsigned int column = 0u; column < 5u; column++)
        {
            bool lit = (((unsigned int)bits >> (4u - column)) & 1u) != 0u;
            g_pixels[(line * BIGFONT_GLYPH_ROWS) + row][(cell * 5u) + column] =
                lit;
        }
    }
}

static void draw_digit(uint8_t digit)
{
    uint8_t cells[BIGFONT_WIDTH];

    for (unsigned int line = 0u; line < 2u; line++)
    {
        bigfont_digit(digit, line == 1u, cells);
        for (unsigned int cell = 0u; cell < BIGFONT_WIDTH; cell++)
        {
            draw_cell(cells[cell], cell, line);
        }
    }
}

/* Probe pixels of the segments (row, column in the 15 x 16 grid). */
static bool seg_a(void)
{
    return g_pixels[0][7];
}
static bool seg_b(void)
{
    return g_pixels[4][10];
}
static bool seg_c(void)
{
    return g_pixels[12][10];
}
static bool seg_d(void)
{
    return g_pixels[15][7];
}
static bool seg_e(void)
{
    return g_pixels[12][4];
}
static bool seg_f(void)
{
    return g_pixels[4][4];
}
static bool seg_g(void)
{
    /* both halves, or neither */
    TEST_ASSERT_EQUAL(g_pixels[7][7], g_pixels[8][7]);
    return g_pixels[7][7];
}

/* Segments a-g of each digit, as on a seven-segment display */
static const char *const SEGMENTS[10] = {
    "abcdef", "bc",     "abdeg", "abcdg",   "bcfg",
    "acdfg",  "acdefg", "abc",   "abcdefg", "abcdfg",
};

static void check_digit(uint8_t digit)
{
    const char *on = SEGMENTS[digit];
    char message[32];

    draw_digit(digit);
    (void)snprintf(message, sizeof(message), "digit %u", digit);
    TEST_ASSERT_EQUAL_MESSAGE(strchr(on, 'a') != NULL, seg_a(), message);
    TEST_ASSERT_EQUAL_MESSAGE(strchr(on, 'b') != NULL, seg_b(), message);
    TEST_ASSERT_EQUAL_MESSAGE(strchr(on, 'c') != NULL, seg_c(), message);
    TEST_ASSERT_EQUAL_MESSAGE(strchr(on, 'd') != NULL, seg_d(), message);
    TEST_ASSERT_EQUAL_MESSAGE(strchr(on, 'e') != NULL, seg_e(), message);
    TEST_ASSERT_EQUAL_MESSAGE(strchr(on, 'f') != NULL, seg_f(), message);
    TEST_ASSERT_EQUAL_MESSAGE(strchr(on, 'g') != NULL, seg_g(), message);
}

static void test_every_digit_lights_its_segments(void)
{
    for (uint8_t digit = 0u; digit < 10u; digit++)
    {
        setUp();
        check_digit(digit);
    }
}

static void test_segments_are_two_pixels_thick(void)
{
    draw_digit(8u);
    TEST_ASSERT_TRUE(g_pixels[1][7]); /* a: rows 0-1 */
    TEST_ASSERT_FALSE(g_pixels[2][7]);
    TEST_ASSERT_TRUE(g_pixels[14][7]); /* d: rows 14-15 */
    TEST_ASSERT_FALSE(g_pixels[13][7]);
    TEST_ASSERT_TRUE(g_pixels[4][3]); /* f: columns 3-4 */
    TEST_ASSERT_FALSE(g_pixels[4][2]);
    TEST_ASSERT_TRUE(g_pixels[4][11]); /* b: columns 10-11 */
    TEST_ASSERT_FALSE(g_pixels[4][12]);
}

static void test_halves_have_the_same_height(void)
{
    /* a at rows 0-1, g at rows 7-8, d at rows 14-15: 5 clear rows in each
     * half (the gap between the lines adds the same to both) */
    draw_digit(8u);
    for (unsigned int row = 2u; row <= 6u; row++)
    {
        TEST_ASSERT_FALSE(g_pixels[row][7]);
        TEST_ASSERT_FALSE(g_pixels[row + 7u][7]);
    }
}

static void test_out_of_range_is_blank(void)
{
    uint8_t cells[BIGFONT_WIDTH];

    bigfont_digit(10u, false, cells);
    for (unsigned int cell = 0u; cell < BIGFONT_WIDTH; cell++)
    {
        TEST_ASSERT_EQUAL_HEX8(BIGFONT_SPACE, cells[cell]);
    }
    TEST_ASSERT_EQUAL_HEX8(0u, bigfont_glyph_row(BIGFONT_GLYPHS, 0u));
    TEST_ASSERT_EQUAL_HEX8(0u, bigfont_glyph_row(0u, BIGFONT_GLYPH_ROWS));
}

static void test_no_code_is_zero(void)
{
    /* code 0 cannot be sent: the protocol's data strings end at a NUL */
    uint8_t cells[BIGFONT_WIDTH];

    for (uint8_t digit = 0u; digit < 10u; digit++)
    {
        for (unsigned int line = 0u; line < 2u; line++)
        {
            bigfont_digit(digit, line == 1u, cells);
            for (unsigned int cell = 0u; cell < BIGFONT_WIDTH; cell++)
            {
                TEST_ASSERT_NOT_EQUAL(0u, cells[cell]);
            }
        }
    }
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_every_digit_lights_its_segments);
    RUN_TEST(test_segments_are_two_pixels_thick);
    RUN_TEST(test_halves_have_the_same_height);
    RUN_TEST(test_out_of_range_is_blank);
    RUN_TEST(test_no_code_is_zero);
    return UNITY_END();
}
