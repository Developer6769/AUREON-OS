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

/* The text's scale: FB_CONSOLE_SCALE, or larger after fb_console_set_scale().
 * The title bar always uses FB_CONSOLE_SCALE, to fit its fixed height. */
static uint32_t scale = FB_CONSOLE_SCALE;
#define CELL_WIDTH_AT(s)  ((FONT_GLYPH_WIDTH + 1) * (s))
#define CELL_HEIGHT_AT(s) ((FONT_GLYPH_HEIGHT + 2) * (s))
#define CELL_WIDTH        CELL_WIDTH_AT(scale)
#define CELL_HEIGHT       CELL_HEIGHT_AT(scale)
#define TITLE_CELL_WIDTH  CELL_WIDTH_AT(FB_CONSOLE_SCALE)
#define TITLE_CELL_HEIGHT CELL_HEIGHT_AT(FB_CONSOLE_SCALE)

/* Where the text grid starts on screen: below the title bar, inside the
 * margins. */
#define ORIGIN_X FB_CONSOLE_MARGIN
#define ORIGIN_Y (FB_CONSOLE_TITLE_HEIGHT + FB_CONSOLE_GAP)
/* The accent line along the bottom of the title bar. */
#define ACCENT_HEIGHT 2

static struct text_grid grid;
static bool ready = false;
static uint32_t background;
static uint32_t title_background, title_text, title_accent, title_clock;
static uint32_t screen_width;
#define TITLE_TEXT_MAX 64
static char title_left[TITLE_TEXT_MAX];
static char title_right[TITLE_TEXT_MAX];
/* Text color for each enum fb_console_color, used as the cells' attribute. */
static uint32_t palette[FB_CONSOLE_COLOR_COUNT];

/* Where the cursor bar is drawn, so it can be erased when it moves. */
static bool cursor_shown = false;
/* While hidden (the desktop has the screen), text still goes into the grid
 * but nothing is drawn. */
static bool hidden = false;
static uint32_t cursor_x, cursor_y;

/* One character cell at pixel (left, top): the glyph in `foreground` on
 * `fill`. */
static void draw_glyph(uint32_t left, uint32_t top, char c, uint32_t foreground, uint32_t fill,
                       uint32_t s)
{
    if (hidden) {
        return;
    }
    framebuffer_fill_rect(left, top, CELL_WIDTH_AT(s), CELL_HEIGHT_AT(s), fill);
    for (unsigned int row = 0; row < FONT_GLYPH_HEIGHT; row++) {
        const uint8_t bits = font_glyph_row(c, row);
        if (bits == 0) {
            continue;
        }
        for (unsigned int column = 0; column < FONT_GLYPH_WIDTH; column++) {
            if (bits & (1u << (FONT_GLYPH_WIDTH - 1 - column))) {
                framebuffer_fill_rect(left + column * s, top + (row + 1) * s, s, s, foreground);
            }
        }
    }
}

static void draw_cell(void *context, uint32_t x, uint32_t y, char c, uint8_t attribute)
{
    (void)context;
    const uint32_t foreground =
        palette[attribute < FB_CONSOLE_COLOR_COUNT ? attribute : FB_CONSOLE_NORMAL];
    draw_glyph(ORIGIN_X + x * CELL_WIDTH, ORIGIN_Y + y * CELL_HEIGHT, c, foreground, background,
               scale);
}

/* The title bar: its background, the accent line, the left text from the
 * first cell and the right text ending at the last. Cells line up with the
 * grid's columns. */
static void draw_title(void)
{
    if (hidden) {
        return;
    }
    framebuffer_fill_rect(0, 0, screen_width, FB_CONSOLE_TITLE_HEIGHT - ACCENT_HEIGHT,
                          title_background);
    framebuffer_fill_rect(0, FB_CONSOLE_TITLE_HEIGHT - ACCENT_HEIGHT, screen_width, ACCENT_HEIGHT,
                          title_accent);
    const uint32_t top = (FB_CONSOLE_TITLE_HEIGHT - ACCENT_HEIGHT - TITLE_CELL_HEIGHT) / 2;
    const uint32_t cells = (screen_width - 2 * FB_CONSOLE_MARGIN) / TITLE_CELL_WIDTH;
    uint32_t x = 0;
    for (const char *p = title_left; *p != '\0' && x < cells; p++, x++) {
        draw_glyph(ORIGIN_X + x * TITLE_CELL_WIDTH, top, *p, title_text, title_background,
                   FB_CONSOLE_SCALE);
    }
    uint32_t length = 0;
    while (title_right[length] != '\0') {
        length++;
    }
    if (length <= cells) {
        for (uint32_t i = 0; i < length; i++) {
            draw_glyph(ORIGIN_X + (cells - length + i) * TITLE_CELL_WIDTH, top, title_right[i],
                       title_clock, title_background, FB_CONSOLE_SCALE);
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
    if (hidden) {
        return;
    }
    framebuffer_fill_rect(ORIGIN_X + x * CELL_WIDTH,
                          ORIGIN_Y + y * CELL_HEIGHT + CELL_HEIGHT - scale, CELL_WIDTH - scale,
                          scale, color);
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
    if (fb->width <= 2 * FB_CONSOLE_MARGIN || fb->height <= ORIGIN_Y + FB_CONSOLE_MARGIN) {
        return false;
    }
    const uint32_t columns = (fb->width - 2 * FB_CONSOLE_MARGIN) / CELL_WIDTH;
    const uint32_t rows = (fb->height - ORIGIN_Y - FB_CONSOLE_MARGIN) / CELL_HEIGHT;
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
    /* ANSI's black, red, green, yellow, blue, magenta, cyan, white, then
     * their bright forms: softened to sit well on the dark background. */
    static const uint8_t ansi[16][3] = {
        {0x50, 0x58, 0x68}, {0xff, 0x6b, 0x6b}, {0x7c, 0xe3, 0x8b}, {0xf5, 0xd5, 0x6e},
        {0x6c, 0xa8, 0xff}, {0xd0, 0x8c, 0xff}, {0x5e, 0xd6, 0xe0}, {0xd0, 0xd0, 0xd0},
        {0x80, 0x88, 0x98}, {0xff, 0x8f, 0x8f}, {0xa6, 0xf5, 0xb0}, {0xff, 0xe8, 0x9a},
        {0x9c, 0xc6, 0xff}, {0xe6, 0xb3, 0xff}, {0x9a, 0xf0, 0xf5}, {0xff, 0xff, 0xff},
    };
    for (int i = 0; i < 16; i++) {
        palette[FB_CONSOLE_ANSI + i] = framebuffer_color(ansi[i][0], ansi[i][1], ansi[i][2]);
    }
    background = framebuffer_color(0x14, 0x18, 0x22);
    title_background = framebuffer_color(0x22, 0x2e, 0x44);
    title_accent = framebuffer_color(0x60, 0xb0, 0xff);
    title_text = framebuffer_color(0xf0, 0xf0, 0xf0);
    title_clock = framebuffer_color(0xa0, 0xc8, 0xff);
    screen_width = fb->width;
    framebuffer_fill_rect(0, 0, fb->width, fb->height, background);
    draw_title();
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

void fb_console_move_cursor(uint32_t x, uint32_t y)
{
    if (!ready) {
        return;
    }
    if (depth >= 2) {
        ready = false;
        return;
    }
    depth++;
    text_grid_move_cursor(&grid, x, y);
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

/* Copy `text` (if not NULL) into `title`, truncated to fit. */
static void set_title_text(char title[TITLE_TEXT_MAX], const char *text)
{
    if (text == NULL) {
        return;
    }
    size_t i = 0;
    for (; text[i] != '\0' && i + 1 < TITLE_TEXT_MAX; i++) {
        title[i] = text[i];
    }
    title[i] = '\0';
}

void fb_console_set_title(const char *left, const char *right)
{
    if (!ready) {
        return;
    }
    if (depth >= 2) {
        ready = false;
        return;
    }
    depth++;
    set_title_text(title_left, left);
    set_title_text(title_right, right);
    draw_title();
    depth--;
}

void fb_console_set_hidden(bool hide)
{
    if (!ready || hide == hidden) {
        return;
    }
    hidden = hide;
    if (!hidden) { /* everything back as it was */
        const struct framebuffer_info *fb = framebuffer_get();
        framebuffer_fill_rect(0, 0, fb->width, fb->height, background);
        draw_title();
        redraw_all(NULL);
        update_cursor();
    }
}

uint32_t fb_console_origin_x(void)
{
    return ORIGIN_X;
}

uint32_t fb_console_origin_y(void)
{
    return ORIGIN_Y;
}

bool fb_console_set_scale(uint32_t new_scale)
{
    if (!ready || new_scale == 0) {
        return false;
    }
    if (new_scale == scale) {
        return true;
    }
    const struct framebuffer_info *fb = framebuffer_get();
    const uint32_t columns = (fb->width - 2 * FB_CONSOLE_MARGIN) / CELL_WIDTH_AT(new_scale);
    const uint32_t rows = (fb->height - ORIGIN_Y - FB_CONSOLE_MARGIN) / CELL_HEIGHT_AT(new_scale);
    if (columns < 20 || rows < 5) {
        return false; /* too little room for a shell */
    }
    char *cells = kmalloc((size_t)columns * rows);
    uint8_t *attributes = kmalloc((size_t)columns * rows);
    char *back_cells = kmalloc((size_t)columns * FB_CONSOLE_SCROLLBACK_ROWS);
    uint8_t *back_attributes = kmalloc((size_t)columns * FB_CONSOLE_SCROLLBACK_ROWS);
    if (cells == NULL || attributes == NULL) {
        kfree(cells);
        kfree(attributes);
        kfree(back_cells);
        kfree(back_attributes);
        return false;
    }
    if (depth >= 2) {
        ready = false;
        return false;
    }
    depth++;
    kfree(grid.cells);
    kfree(grid.attributes);
    kfree(grid.scrollback_cells);
    kfree(grid.scrollback_attributes);
    const uint8_t attribute = grid.attribute;
    scale = new_scale;
    /* A fresh grid, empty: the old text does not fit the new cells. */
    text_grid_init(&grid, cells, attributes, columns, rows, draw_cell, redraw_all, NULL);
    if (back_cells != NULL && back_attributes != NULL) {
        text_grid_set_scrollback(&grid, back_cells, back_attributes, FB_CONSOLE_SCROLLBACK_ROWS);
    } else {
        kfree(back_cells);
        kfree(back_attributes);
    }
    text_grid_set_attribute(&grid, attribute);
    if (!hidden) {
        framebuffer_fill_rect(0, 0, fb->width, fb->height, background);
        draw_title();
        redraw_all(NULL);
    }
    cursor_shown = false;
    update_cursor();
    depth--;
    return true;
}

uint32_t fb_console_scale(void)
{
    return ready ? scale : 0;
}
