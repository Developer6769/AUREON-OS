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
static uint32_t foreground, background;

/* Where the cursor bar is drawn, so it can be erased when it moves. */
static bool cursor_shown = false;
static uint32_t cursor_x, cursor_y;

static void draw_cell(void *context, uint32_t x, uint32_t y, char c)
{
    (void)context;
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
            draw_cell(context, x, y, text_grid_cell(&grid, x, y));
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
    if (cursor_shown && (cursor_x != grid.cursor_x || cursor_y != grid.cursor_y)) {
        draw_cursor_bar(cursor_x, cursor_y, background);
        cursor_shown = false;
    }
    if (!cursor_shown && grid.cursor_x < grid.columns) {
        cursor_x = grid.cursor_x;
        cursor_y = grid.cursor_y;
        draw_cursor_bar(cursor_x, cursor_y, foreground);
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
    if (cells == NULL) {
        return false;
    }
    foreground = framebuffer_color(0xd0, 0xd0, 0xd0);
    background = framebuffer_color(0, 0, 0);
    text_grid_init(&grid, cells, columns, rows, draw_cell, redraw_all, NULL);
    ready = true;
    update_cursor();
    return true;
}

bool fb_console_ready(void)
{
    return ready;
}

void fb_console_putc(char c)
{
    if (!ready) {
        return;
    }
    text_grid_putc(&grid, c);
    update_cursor();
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
