/*
 * drivers/video/text_grid.c - A grid of character cells. See text_grid.h.
 */
#include "drivers/video/text_grid.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

static size_t index_of(const struct text_grid *grid, uint32_t x, uint32_t y)
{
    return (size_t)y * grid->columns + x;
}

/* Blank `count` cells from `start`: spaces with the default attribute. */
static void blank(struct text_grid *grid, size_t start, size_t count)
{
    for (size_t i = start; i < start + count; i++) {
        grid->cells[i] = ' ';
        grid->attributes[i] = TEXT_GRID_DEFAULT_ATTRIBUTE;
    }
}

void text_grid_clear(struct text_grid *grid)
{
    blank(grid, 0, (size_t)grid->columns * grid->rows);
    grid->cursor_x = 0;
    grid->cursor_y = 0;
    grid->scrollback_count = 0;
    grid->scrollback_next = 0;
    grid->view_offset = 0;
    grid->redraw_all(grid->context);
}

void text_grid_move_cursor(struct text_grid *grid, uint32_t x, uint32_t y)
{
    grid->cursor_x = x < grid->columns ? x : grid->columns - 1;
    grid->cursor_y = y < grid->rows ? y : grid->rows - 1;
    if (grid->view_offset != 0) {
        grid->view_offset = 0;
        grid->redraw_all(grid->context);
    }
}

void text_grid_set_scrollback(struct text_grid *grid, char *cells, uint8_t *attributes,
                              uint32_t capacity)
{
    grid->scrollback_cells = cells;
    grid->scrollback_attributes = attributes;
    grid->scrollback_capacity = (cells != NULL && attributes != NULL) ? capacity : 0;
    grid->scrollback_count = 0;
    grid->scrollback_next = 0;
    if (grid->view_offset != 0) {
        grid->view_offset = 0;
        grid->redraw_all(grid->context);
    }
}

/* Keep grid row 0, about to scroll off, in the scrollback ring. */
static void keep_top_row(struct text_grid *grid)
{
    if (grid->scrollback_capacity == 0) {
        return;
    }
    const size_t slot = (size_t)grid->scrollback_next * grid->columns;
    for (size_t x = 0; x < grid->columns; x++) {
        grid->scrollback_cells[slot + x] = grid->cells[x];
        grid->scrollback_attributes[slot + x] = grid->attributes[x];
    }
    grid->scrollback_next = (grid->scrollback_next + 1) % grid->scrollback_capacity;
    if (grid->scrollback_count < grid->scrollback_capacity) {
        grid->scrollback_count++;
    }
}

uint32_t text_grid_scroll_view(struct text_grid *grid, int32_t delta)
{
    int64_t offset = (int64_t)grid->view_offset + delta;
    if (offset < 0) {
        offset = 0;
    }
    if (offset > grid->scrollback_count) {
        offset = grid->scrollback_count;
    }
    if ((uint32_t)offset != grid->view_offset) {
        grid->view_offset = (uint32_t)offset;
        grid->redraw_all(grid->context);
    }
    return grid->view_offset;
}

void text_grid_visible(const struct text_grid *grid, uint32_t x, uint32_t y, char *c,
                       uint8_t *attribute)
{
    *c = ' ';
    *attribute = TEXT_GRID_DEFAULT_ATTRIBUTE;
    if (x >= grid->columns || y >= grid->rows) {
        return;
    }
    if (y >= grid->view_offset) {
        const size_t i = index_of(grid, x, y - grid->view_offset);
        *c = grid->cells[i];
        *attribute = grid->attributes[i];
        return;
    }
    /* Scrollback row `age` back from the newest, 1 being the newest. */
    const uint32_t age = grid->view_offset - y;
    const uint32_t slot =
        (grid->scrollback_next + grid->scrollback_capacity - age) % grid->scrollback_capacity;
    const size_t i = (size_t)slot * grid->columns + x;
    *c = grid->scrollback_cells[i];
    *attribute = grid->scrollback_attributes[i];
}

/* Writing shows the bottom: return there first if the view was moved. */
static void return_to_bottom(struct text_grid *grid)
{
    if (grid->view_offset != 0) {
        grid->view_offset = 0;
        grid->redraw_all(grid->context);
    }
}

bool text_grid_init(struct text_grid *grid, char *cells, uint8_t *attributes, uint32_t columns,
                    uint32_t rows,
                    void (*draw_cell)(void *context, uint32_t x, uint32_t y, char c,
                                      uint8_t attribute),
                    void (*redraw_all)(void *context), void *context)
{
    if (columns == 0 || rows == 0) {
        return false;
    }
    *grid = (struct text_grid){
        .cells = cells,
        .attributes = attributes,
        .columns = columns,
        .rows = rows,
        .attribute = TEXT_GRID_DEFAULT_ATTRIBUTE,
        .draw_cell = draw_cell,
        .redraw_all = redraw_all,
        .context = context,
    };
    text_grid_clear(grid);
    return true;
}

void text_grid_set_attribute(struct text_grid *grid, uint8_t attribute)
{
    grid->attribute = attribute;
}

/* Move to the start of the next line, scrolling if this was the last. */
static void new_line(struct text_grid *grid)
{
    grid->cursor_x = 0;
    if (grid->cursor_y + 1 < grid->rows) {
        grid->cursor_y++;
        return;
    }
    keep_top_row(grid);
    const size_t row_size = grid->columns;
    const size_t moved = (size_t)(grid->rows - 1) * row_size;
    for (size_t i = 0; i < moved; i++) {
        grid->cells[i] = grid->cells[i + row_size];
        grid->attributes[i] = grid->attributes[i + row_size];
    }
    blank(grid, moved, row_size);
    grid->redraw_all(grid->context);
}

static void store(struct text_grid *grid, char c)
{
    if (grid->cursor_x == grid->columns) {
        new_line(grid);
    }
    const size_t i = index_of(grid, grid->cursor_x, grid->cursor_y);
    grid->cells[i] = c;
    grid->attributes[i] = grid->attribute;
    grid->draw_cell(grid->context, grid->cursor_x, grid->cursor_y, c, grid->attribute);
    grid->cursor_x++;
}

void text_grid_putc(struct text_grid *grid, char c)
{
    return_to_bottom(grid);
    switch (c) {
    case '\n':
        new_line(grid);
        break;
    case '\r':
        grid->cursor_x = 0;
        break;
    case '\t':
        do {
            store(grid, ' ');
        } while (grid->cursor_x % TEXT_GRID_TAB_WIDTH != 0 && grid->cursor_x < grid->columns);
        break;
    case '\b':
        if (grid->cursor_x > 0) {
            grid->cursor_x--;
        } else if (grid->cursor_y > 0) {
            grid->cursor_y--;
            grid->cursor_x = grid->columns - 1;
        }
        break;
    default:
        store(grid, c);
        break;
    }
}

char text_grid_cell(const struct text_grid *grid, uint32_t x, uint32_t y)
{
    if (x >= grid->columns || y >= grid->rows) {
        return '\0';
    }
    return grid->cells[index_of(grid, x, y)];
}

uint8_t text_grid_attribute(const struct text_grid *grid, uint32_t x, uint32_t y)
{
    if (x >= grid->columns || y >= grid->rows) {
        return TEXT_GRID_DEFAULT_ATTRIBUTE;
    }
    return grid->attributes[index_of(grid, x, y)];
}
