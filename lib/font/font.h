/*
 * lib/font/font.h - Text at any size, with smooth edges.
 *
 * A font is the outlines of printable ASCII (0x20-0x7e): lines and quadratic
 * curves, in units of which `units` make the font's size. font_draw() turns one
 * character into how much of each pixel it covers. Sizes and widths are in
 * 1/64 pixel. Whole numbers only, and no memory but the caller's.
 *
 * Pure computation, also compiled into the host-side unit tests
 * (tests/unit/test_outline.c).
 */
#ifndef AUREON_LIB_FONT_H
#define AUREON_LIB_FONT_H

#include <stdbool.h>
#include <stdint.h>

#define FONT_CHARS 95

/* `flags` of a point. One not on the curve pulls the line between the two
 * around it, which are. Each contour starts with one that is on it. */
#define FONT_ON  1u
#define FONT_END 2u /* of a contour, which goes back to its start */

struct font_point {
    int16_t x, y; /* y up, from the line the text stands on */
    uint8_t flags;
};

struct font_glyph {
    uint16_t first, count; /* its points */
    uint16_t advance;      /* from this character to the next */
};

struct font {
    uint16_t units, ascent, descent;
    const struct font_point *points;
    const struct font_glyph *glyphs;
    int slant; /* how far to the right 256 units up are */
};

extern const struct font font_ui, font_ui_bold, font_mono;
extern const struct font font_ui_italic, font_ui_bold_italic; /* the first two, slanted */

/* Where a character's pixels are, from the pen on the line it stands on. */
struct font_image {
    int left, top; /* the first pixel: `top` rows above the line */
    int width, height;
};

/* The distance to the next character, in 1/64 pixel. Anything that is not
 * printable ASCII counts as '?'. */
int font_advance(const struct font *font, char c, int size);

/* The pixels above the line, and below it, that text of `size` needs. */
int font_ascent(const struct font *font, int size);
int font_descent(const struct font *font, int size);

/*
 * Draw `c` into `coverage`, `room` bytes: 0 (outside) to 255 a pixel, row after
 * row, image->width in each. `scratch` is as many int32_t. False if it does not
 * fit; one with nothing to see, such as a space, is 0 wide.
 */
bool font_draw(const struct font *font, char c, int size, uint8_t *coverage, int32_t *scratch,
               int room, struct font_image *image);

#endif /* AUREON_LIB_FONT_H */
