/*
 * tests/unit/test_outline.c - Host tests for lib/font/font.c.
 */
#include "lib/font/font.h"

#include "unit_test.h"

#define ROOM 40000

static uint8_t pixels[ROOM + 1];
static int32_t scratch[ROOM];

/* '!' is a square of 2 by 2 pixels at size 8 with a hole of 1 by 1 in it, a
 * quarter of a pixel to the right; '"' is a triangle; '#' is one curve and the
 * line back. The rest is empty. */
static const struct font_point points[] = {
    {1, 0, FONT_ON},
    {9, 0, FONT_ON},
    {9, 8, FONT_ON},
    {1, 8, FONT_ON | FONT_END},
    {3, 2, FONT_ON},
    {3, 6, FONT_ON},
    {7, 6, FONT_ON},
    {7, 2, FONT_ON | FONT_END},
    {0, 0, FONT_ON},
    {16, 0, FONT_ON},
    {0, 16, FONT_ON | FONT_END},
    {-16, 0, FONT_ON},
    {0, 32, 0},
    {16, 0, FONT_ON | FONT_END},
};
static const struct font_glyph glyphs[FONT_CHARS] = {
    {0, 0, 8}, {0, 8, 10}, {8, 3, 16}, {11, 3, 32}};
static const struct font simple = {32, 24, 8, points, glyphs, 0};
static const struct font slanted = {32, 24, 8, points, glyphs, 128};

static int covered(const struct font_image *image)
{
    int sum = 0;
    for (int i = 0; i < image->width * image->height; i++) {
        sum += pixels[i];
    }
    return sum;
}

int main(void)
{
    struct font_image image;
    const int size = 8 * 64; /* 4 units a pixel */

    CHECK_EQ(font_draw(&simple, ' ', size, pixels, scratch, ROOM, &image), true);
    CHECK_EQ(image.width, 0);
    CHECK_EQ(font_advance(&simple, '!', size), 160);
    CHECK_EQ(font_ascent(&simple, size), 6);
    CHECK_EQ(font_descent(&simple, size), 2);

    /* 4 pixels, less one in the middle. */
    CHECK_EQ(font_draw(&simple, '!', size, pixels, scratch, ROOM, &image), true);
    CHECK_EQ(image.left, 0);
    CHECK_EQ(image.top, 2);
    CHECK_EQ(image.width, 3);
    CHECK_EQ(image.height, 2);
    /* From 1/4: the hole is from 3/4 to 7/4 across, 1/2 to 3/2 down. */
    CHECK_EQ(pixels[0], 160); /* 3/4 - 1/4 * 1/2 = 5/8 */
    CHECK_EQ(pixels[1], 160); /* 1 - 3/4 * 1/2 */
    CHECK_EQ(pixels[2], 64);
    CHECK_EQ(pixels[3], 160);

    /* Slanted, its top is a pixel to the right; as much is inside. */
    CHECK_EQ(font_draw(&slanted, '!', size, pixels, scratch, ROOM, &image), true);
    CHECK_EQ(image.width, 4);
    const int inside = covered(&image);
    CHECK_EQ(inside >= 755 && inside <= 770, true);

    /* Half of 4 by 4 pixels; the diagonal cuts pixels in two. */
    CHECK_EQ(font_draw(&simple, '"', size, pixels, scratch, ROOM, &image), true);
    CHECK_EQ(image.width, 4);
    CHECK_EQ(pixels[0], 128);
    CHECK_EQ(pixels[1], 0);
    CHECK_EQ(pixels[4], 255);
    CHECK_EQ(pixels[5], 128);
    CHECK_EQ(pixels[15], 128);

    /* Under a parabola: two thirds of its box, 8 by 4 pixels; to the left of
     * the pen too. */
    CHECK_EQ(font_draw(&simple, '#', size, pixels, scratch, ROOM, &image), true);
    CHECK_EQ(image.left, -4);
    const int area = covered(&image) * 3 / 255;
    CHECK_EQ(area >= 62 && area <= 64, true);

    /* What does not fit is refused, and nothing is written. */
    pixels[0] = 7;
    CHECK_EQ(font_draw(&simple, '"', size, pixels, scratch, 15, &image), false);
    CHECK_EQ(pixels[0], 7);

    /* The real fonts: every character at every size stays inside its box, and
     * has something to see in it. */
    static const struct font *const fonts[] = {&font_ui, &font_ui_bold, &font_mono, &font_ui_italic,
                                               &font_ui_bold_italic};
    int empty = 0, over = 0, refused = 0, outside = 0;
    pixels[ROOM] = 0xa5;
    for (int f = 0; f < 5; f++) {
        for (int s = 6 * 64; s <= 96 * 64; s += 61) {
            for (char c = ' '; c <= '~'; c++) {
                refused += !font_draw(fonts[f], c, s, pixels, scratch, ROOM, &image);
                empty += c != ' ' && covered(&image) == 0;
                over += image.top > font_ascent(fonts[f], s) ||
                        image.height - image.top > font_descent(fonts[f], s);
                /* The outline closes: past its right edge nothing is inside, so
                 * at a big size a corner of the box is outside. */
                outside += c == 'O' && s > 40 * 64 && pixels[image.width - 1] != 0;
            }
        }
    }
    CHECK_EQ(refused, 0);
    CHECK_EQ(empty, 0);
    CHECK_EQ(over, 0);
    CHECK_EQ(outside, 0);
    CHECK_EQ(pixels[ROOM], 0xa5);
    for (char c = ' '; c <= '~'; c++) {
        CHECK_EQ(font_advance(&font_mono, c, 983), font_advance(&font_mono, 'M', 983));
    }
    CHECK_EQ(font_advance(&font_ui, '\n', size), font_advance(&font_ui, '?', size));

    UNIT_TEST_MAIN_END("outline");
}
