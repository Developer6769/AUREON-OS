/*
 * tests/unit/test_font.c - Host tests for drivers/video/font.c.
 */
#include "drivers/video/font.h"
#include "unit_test.h"

#include <stdbool.h>
#include <stddef.h>
#include <string.h>

static void test_every_glyph_is_well_formed(void)
{
    for (int c = FONT_FIRST; c <= FONT_LAST; c++) {
        for (unsigned int row = 0; row < FONT_GLYPH_HEIGHT; row++) {
            const char *art = font_glyph_art((char)c, row);
            CHECK_EQ(art != NULL, true);
            if (art == NULL) {
                continue;
            }
            CHECK_EQ(strlen(art), FONT_GLYPH_WIDTH);
            for (size_t x = 0; x < strlen(art); x++) {
                if (art[x] != '#' && art[x] != '.') {
                    fprintf(stderr, "    glyph '%c' row %u has '%c'\n", c, row, art[x]);
                }
                CHECK_EQ(art[x] == '#' || art[x] == '.', true);
            }
        }
    }
}

/* Only the space is blank; every other glyph has a pixel set. */
static void test_only_space_is_blank(void)
{
    for (int c = FONT_FIRST; c <= FONT_LAST; c++) {
        unsigned int set = 0;
        for (unsigned int row = 0; row < FONT_GLYPH_HEIGHT; row++) {
            set |= font_glyph_row((char)c, row);
        }
        CHECK_EQ(set == 0, c == ' ');
    }
}

/* No two characters look the same. */
static void test_glyphs_are_distinct(void)
{
    for (int a = FONT_FIRST; a <= FONT_LAST; a++) {
        for (int b = a + 1; b <= FONT_LAST; b++) {
            bool same = true;
            for (unsigned int row = 0; row < FONT_GLYPH_HEIGHT && same; row++) {
                same = font_glyph_row((char)a, row) == font_glyph_row((char)b, row);
            }
            if (same) {
                fprintf(stderr, "    '%c' and '%c' have the same glyph\n", a, b);
            }
            CHECK_EQ(same, false);
        }
    }
}

static void test_bit_order(void)
{
    /* Bit 4 is the leftmost pixel. */
    CHECK_EQ(font_glyph_row('A', 3), 0x1f); /* "#####" */
    CHECK_EQ(font_glyph_row('A', 0), 0x0e); /* ".###." */
    CHECK_EQ(font_glyph_row('L', 0), 0x10); /* "#...." */
    CHECK_EQ(font_glyph_row('d', 0), 0x01); /* "....#" */
    for (unsigned int row = 0; row < FONT_GLYPH_HEIGHT; row++) {
        CHECK_EQ(font_glyph_row('|', row), 0x04);
    }
}

static void test_fallback_and_ranges(void)
{
    const char outside[] = {'\0', '\n', '\x1f', '\x7f', (char)0x80, (char)0xff};
    for (size_t i = 0; i < sizeof outside; i++) {
        CHECK_EQ(font_glyph_row(outside[i], 0), 0x1f);
        CHECK_EQ(font_glyph_row(outside[i], 3), 0x11);
        CHECK_EQ(font_glyph_row(outside[i], 6), 0x1f);
    }
    CHECK_EQ(font_glyph_row('A', FONT_GLYPH_HEIGHT), 0);
    CHECK_EQ(font_glyph_art('A', FONT_GLYPH_HEIGHT) == NULL, true);
    CHECK_EQ(font_glyph_row('A', 1000), 0);
}

int main(void)
{
    test_every_glyph_is_well_formed();
    test_only_space_is_blank();
    test_glyphs_are_distinct();
    test_bit_order();
    test_fallback_and_ranges();
    UNIT_TEST_MAIN_END("font");
}
