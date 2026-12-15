/*
 * drivers/video/font.h - The kernel's bitmap font.
 *
 * Printable ASCII (0x20-0x7e), each glyph 5 pixels wide and 7 tall, drawn
 * in font.c as rows of '#' (set) and '.' (clear) so it can be read and
 * reviewed as it will look. Any other character is drawn as a box.
 *
 * Pure computation with no hardware access, also compiled into the host-side
 * unit tests (tests/unit/test_font.c). The boot test parses font.c too, to
 * render the text it expects on screen.
 */
#ifndef AUREON_DRIVERS_VIDEO_FONT_H
#define AUREON_DRIVERS_VIDEO_FONT_H

#include <stdint.h>

#define FONT_GLYPH_WIDTH  5
#define FONT_GLYPH_HEIGHT 7
#define FONT_FIRST        ' '
#define FONT_LAST         '~'
#define FONT_GLYPH_COUNT  (FONT_LAST - FONT_FIRST + 1)

/*
 * Row `row` (0 = top) of the glyph for `c`, as FONT_GLYPH_WIDTH bits: bit
 * FONT_GLYPH_WIDTH - 1 is the leftmost pixel. 0 for a row out of range.
 */
uint8_t font_glyph_row(char c, unsigned int row);

/* The same row as drawn in font.c: FONT_GLYPH_WIDTH characters of '#' and
 * '.', or NULL for a row out of range. For checking the table. */
const char *font_glyph_art(char c, unsigned int row);

#endif /* AUREON_DRIVERS_VIDEO_FONT_H */
