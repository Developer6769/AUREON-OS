/*
 * drivers/video/fb_console.h - Text on the framebuffer.
 *
 * A text grid (text_grid.h) drawn with the kernel font (font.h). Each
 * 5x7 glyph is drawn at FB_CONSOLE_SCALE times its size in a cell with one
 * blank column on the right and one blank row above and below:
 *
 *   cell width  = (FONT_GLYPH_WIDTH + 1) * FB_CONSOLE_SCALE   = 12 pixels
 *   cell height = (FONT_GLYPH_HEIGHT + 2) * FB_CONSOLE_SCALE  = 18 pixels
 *
 * The glyph's top left pixel is FB_CONSOLE_SCALE pixels below the cell's.
 * The cursor is a bar in the blank row under the glyph, so it never
 * touches a character's pixels. Text is light gray on black unless
 * fb_console_set_color() changes it; the cursor bar takes the current color.
 */
#ifndef AUREON_DRIVERS_VIDEO_FB_CONSOLE_H
#define AUREON_DRIVERS_VIDEO_FB_CONSOLE_H

#include <stdbool.h>
#include <stdint.h>

#define FB_CONSOLE_SCALE 2

/*
 * Screen layout: a title bar across the top (its last 2 pixel rows an accent
 * line), a gap, then the text grid, with margins left, right and below.
 */
#define FB_CONSOLE_TITLE_HEIGHT 28
#define FB_CONSOLE_GAP          8
#define FB_CONSOLE_MARGIN       12

/* Rows kept after they scroll off the top, for PageUp. */
#define FB_CONSOLE_SCROLLBACK_ROWS 500

/*
 * Set up the console on the framebuffer from framebuffer_init(), with as
 * many cells as fit. Needs the kernel heap. Returns false if there is no
 * framebuffer or it is too small for one cell.
 */
bool fb_console_init(void);

/* Blank every cell and put the cursor at the top left. */
void fb_console_clear(void);

/* Move the view `delta` rows back into the scrollback (positive) or
 * forward (negative). The next character written returns it to the
 * bottom. */
void fb_console_scroll_view(int32_t delta);

/* Set the title bar's text: `left` from its left edge, `right` ending at
 * its right edge. NULL keeps that side as it is. At most 63 characters. */
void fb_console_set_title(const char *left, const char *right);

/* Hide the console while something else draws on the whole screen (the
 * desktop): text still goes into the grid, but nothing is drawn. Showing
 * it again redraws the title bar and every cell. */
void fb_console_set_hidden(bool hide);

/* Where the text grid's top left pixel is. */
uint32_t fb_console_origin_x(void);
uint32_t fb_console_origin_y(void);

/* Whether fb_console_init() succeeded. */
bool fb_console_ready(void);

enum fb_console_color {
    FB_CONSOLE_NORMAL, /* light gray, the starting color */
    FB_CONSOLE_ALERT,  /* red, for fatal errors */
    FB_CONSOLE_TAG,    /* blue, for the tag that starts a kernel message */
    FB_CONSOLE_PROMPT, /* green, for the shell's prompt */
    /* The 16 ANSI colors (SGR 30-37, then 90-97 bright), for programs. */
    FB_CONSOLE_ANSI,
    FB_CONSOLE_COLOR_COUNT = FB_CONSOLE_ANSI + 16,
};

/*
 * Draw the characters written from now on in `color`. Characters already on
 * screen keep theirs, also when they scroll.
 */
void fb_console_set_color(enum fb_console_color color);

/* Write a character, with text_grid_putc()'s handling of control
 * characters. Does nothing before fb_console_init() succeeds. */
void fb_console_putc(char c);

/* Put the cursor at column x, row y (from 0), clamped to the grid. */
void fb_console_move_cursor(uint32_t x, uint32_t y);

/* Grid and cell size, for the boot log. 0 before initialization. */
uint32_t fb_console_columns(void);
uint32_t fb_console_rows(void);
uint32_t fb_console_cell_width(void);
uint32_t fb_console_cell_height(void);

/* Draw the text at `scale` times the font's size (FB_CONSOLE_SCALE at first):
 * the grid is made anew for the cells that now fit, empty, the title bar
 * left as it is. False, and nothing changed, if too few cells would fit or
 * there is not the memory. */
bool fb_console_set_scale(uint32_t scale);
uint32_t fb_console_scale(void);

#endif /* AUREON_DRIVERS_VIDEO_FB_CONSOLE_H */
