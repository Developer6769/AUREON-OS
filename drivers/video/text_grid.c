/*
 * drivers/video/text_grid.c - A grid of character cells. See text_grid.h.
 */
#include "drivers/video/text_grid.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

static char *cell_at(const struct text_grid *grid, uint32_t x, uint32_t y)
{
    return &grid->cells[(size_t)y * grid->columns + x];
}

static void fill_spaces(char *start, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        start[i] = ' ';
    }
}

void text_grid_clear(struct text_grid *grid)
{
    fill_spaces(grid->cells, (size_t)grid->columns * grid->rows);
    grid->cursor_x = 0;
    grid->cursor_y = 0;
    grid->redraw_all(grid->context);
}

bool text_grid_init(struct text_grid *grid, char *cells, uint32_t columns, uint32_t rows,
                    void (*draw_cell)(void *context, uint32_t x, uint32_t y, char c),
                    void (*redraw_all)(void *context), void *context)
{
    if (columns == 0 || rows == 0) {
        return false;
    }
    *grid = (struct text_grid){
        .cells = cells,
        .columns = columns,
        .rows = rows,
        .draw_cell = draw_cell,
        .redraw_all = redraw_all,
        .context = context,
    };
    text_grid_clear(grid);
    return true;
}

/* Move to the start of the next line, scrolling if this was the last. */
static void new_line(struct text_grid *grid)
{
    grid->cursor_x = 0;
    if (grid->cursor_y + 1 < grid->rows) {
        grid->cursor_y++;
        return;
    }
    const size_t row_size = grid->columns;
    const size_t moved = (size_t)(grid->rows - 1) * row_size;
    char *cells = grid->cells;
    for (size_t i = 0; i < moved; i++) {
        cells[i] = cells[i + row_size];
    }
    fill_spaces(cells + moved, row_size);
    grid->redraw_all(grid->context);
}

static void store(struct text_grid *grid, char c)
{
    if (grid->cursor_x == grid->columns) {
        new_line(grid);
    }
    *cell_at(grid, grid->cursor_x, grid->cursor_y) = c;
    grid->draw_cell(grid->context, grid->cursor_x, grid->cursor_y, c);
    grid->cursor_x++;
}

void text_grid_putc(struct text_grid *grid, char c)
{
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
    return *cell_at(grid, x, y);
}
