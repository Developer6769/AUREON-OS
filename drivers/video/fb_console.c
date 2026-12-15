/*
 * drivers/video/fb_console.c - Text on the framebuffer. See fb_console.h.
 */
#include "drivers/video/fb_console.h"

#include "drivers/video/font.h"
#include "drivers/video/framebuffer.h"
#include "drivers/video/text_grid.h"
#include "mm/kheap.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CELL_WIDTH  ((FONT_GLYPH_WIDTH + 1) * FB_CONSOLE_SCALE)
#define CELL_HEIGHT ((FONT_GLYPH_HEIGHT + 2) * FB_CONSOLE_SCALE)

static struct text_grid grid;
static bool ready = false;
static uint32_t background;
/* Text color for each enum fb_console_color, used as the cells' attribute. */
static uint32_t palette[FB_CONSOLE_COLOR_COUNT];

/* Where the cursor bar is drawn, so it can be erased when it moves. */
static bool cursor_shown = false;
static uint32_t cursor_x, cursor_y;

static void draw_cell(void *context, uint32_t x, uint32_t y, char c, uint8_t attribute)
{
    (void)context;
    const uint32_t foreground =
        palette[attribute < FB_CONSOLE_COLOR_COUNT ? attribute : FB_CONSOLE_NORMAL];
    const uint32_t left = x * CELL_WIDTH;
    const uint32_t top = y * CELL_HEIGHT;
    framebuffer_fill_rect(left, top, CELL_WIDTH, CELL_HEIGHT, background);
    for (unsigned int row = 0; row < FONT_GLYPH_HEIGHT; row++) {
        const uint8_t bits = font_glyph_row(c, row);
        if (bits == 0) {
            continue;
        }
        for (unsigned int column = 0; column < FONT_GLYPH_WIDTH; column++) {
            if (bits & (1u << (FONT_GLYPH_WIDTH - 1 - column))) {
                framebuffer_fill_rect(left + column * FB_CONSOLE_SCALE,
                                      top + (row + 1) * FB_CONSOLE_SCALE, FB_CONSOLE_SCALE,
                                      FB_CONSOLE_SCALE, foreground);
            }
        }
    }
}

static void redraw_all(void *context)
{
    for (uint32_t y = 0; y < grid.rows; y++) {
        for (uint32_t x = 0; x < grid.columns; x++) {
            char ch;
            uint8_t attribute;
            text_grid_visible(&grid, x, y, &ch, &attribute);
            draw_cell(context, x, y, ch, attribute);
        }
    }
    /* Every cell was redrawn, the cursor's included. */
    cursor_shown = false;
}

static void draw_cursor_bar(uint32_t x, uint32_t y, uint32_t color)
{
    framebuffer_fill_rect(x * CELL_WIDTH, y * CELL_HEIGHT + CELL_HEIGHT - FB_CONSOLE_SCALE,
                          CELL_WIDTH - FB_CONSOLE_SCALE, FB_CONSOLE_SCALE, color);
}

/* Move the cursor bar to the grid's cursor. While a wrap is pending the
 * cursor is past the last column, and no bar is drawn. */
static void update_cursor(void)
{
    if (cursor_shown &&
        (cursor_x != grid.cursor_x || cursor_y != grid.cursor_y || grid.view_offset != 0)) {
        draw_cursor_bar(cursor_x, cursor_y, background);
        cursor_shown = false;
    }
    /* No bar while the view is moved back: the cursor is below it. */
    if (!cursor_shown && grid.cursor_x < grid.columns && grid.view_offset == 0) {
        cursor_x = grid.cursor_x;
        cursor_y = grid.cursor_y;
        draw_cursor_bar(cursor_x, cursor_y, palette[grid.attribute]);
        cursor_shown = true;
    }
}

bool fb_console_init(void)
{
    const struct framebuffer_info *fb = framebuffer_get();
    if (fb == NULL) {
        return false;
    }
    const uint32_t columns = fb->width / CELL_WIDTH;
    const uint32_t rows = fb->height / CELL_HEIGHT;
    if (columns == 0 || rows == 0) {
        return false;
    }
    char *cells = kmalloc((size_t)columns * rows);
    uint8_t *attributes = kmalloc((size_t)columns * rows);
    if (cells == NULL || attributes == NULL) {
        kfree(cells);
        kfree(attributes);
        return false;
    }
    palette[FB_CONSOLE_NORMAL] = framebuffer_color(0xd0, 0xd0, 0xd0);
    palette[FB_CONSOLE_ALERT] = framebuffer_color(0xff, 0x50, 0x50);
    palette[FB_CONSOLE_TAG] = framebuffer_color(0x60, 0xb0, 0xff);
    palette[FB_CONSOLE_PROMPT] = framebuffer_color(0x60, 0xe0, 0x80);
    background = framebuffer_color(0, 0, 0);
    text_grid_init(&grid, cells, attributes, columns, rows, draw_cell, redraw_all, NULL);
    /* Scrollback is a nicety: without the memory for it, go on without. */
    char *back_cells = kmalloc((size_t)columns * FB_CONSOLE_SCROLLBACK_ROWS);
    uint8_t *back_attributes = kmalloc((size_t)columns * FB_CONSOLE_SCROLLBACK_ROWS);
    if (back_cells != NULL && back_attributes != NULL) {
        text_grid_set_scrollback(&grid, back_cells, back_attributes, FB_CONSOLE_SCROLLBACK_ROWS);
    } else {
        kfree(back_cells);
        kfree(back_attributes);
    }
    ready = true;
    update_cursor();
    return true;
}

bool fb_console_ready(void)
{
    return ready;
}

/*
 * How many fb_console_putc() calls are running. On one CPU a second can only
 * start inside the first through an exception or interrupt that prints, such
 * as a fault in the drawing code reporting itself. The grid stays in bounds
 * however it is interrupted, so one nested call is allowed: that is how a
 * fatal report still reaches the screen. A third means the drawing itself
 * keeps faulting, and the screen is given up so the serial report can go on.
 */
static unsigned int depth = 0;

void fb_console_putc(char c)
{
    if (!ready) {
        return;
    }
    if (depth >= 2) {
        ready = false;
        return;
    }
    depth++;
    text_grid_putc(&grid, c);
    update_cursor();
    depth--;
}

void fb_console_set_color(enum fb_console_color color)
{
    if (!ready || color >= FB_CONSOLE_COLOR_COUNT || grid.attribute == color) {
        return;
    }
    /* The cursor is redrawn in the new color: drawing, so guarded as in
     * fb_console_putc(). */
    if (depth >= 2) {
        ready = false;
        return;
    }
    depth++;
    text_grid_set_attribute(&grid, (uint8_t)color);
    update_cursor();
    depth--;
}

uint32_t fb_console_columns(void)
{
    return ready ? grid.columns : 0;
}

uint32_t fb_console_rows(void)
{
    return ready ? grid.rows : 0;
}

uint32_t fb_console_cell_width(void)
{
    return ready ? CELL_WIDTH : 0;
}

uint32_t fb_console_cell_height(void)
{
    return ready ? CELL_HEIGHT : 0;
}

void fb_console_clear(void)
{
    if (!ready) {
        return;
    }
    if (depth >= 2) {
        ready = false;
        return;
    }
    depth++;
    text_grid_clear(&grid);
    update_cursor();
    depth--;
}

void fb_console_scroll_view(int32_t delta)
{
    if (!ready) {
        return;
    }
    if (depth >= 2) {
        ready = false;
        return;
    }
    depth++;
    text_grid_scroll_view(&grid, delta);
    update_cursor();
    depth--;
}
