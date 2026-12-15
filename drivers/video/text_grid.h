/*
 * drivers/video/text_grid.h - A grid of character cells with a cursor.
 *
 * The text side of a console, independent of how cells are drawn: writing
 * a character stores it at the cursor and asks the owner to draw that cell;
 * scrolling asks the owner to redraw everything.
 *
 *   - Printable characters (and any other byte not listed below) are stored
 *     at the cursor, which then moves right.
 *   - Wrapping is deferred, as on most terminals: after the last column the
 *     cursor waits past the edge, and only the next stored character moves
 *     it to a new line. So a line exactly as wide as the grid, followed by
 *     '\n', does not leave an empty line.
 *   - '\n' moves to the start of the next line; '\r' to the start of this
 *     one; '\t' stores spaces up to the next multiple of 8 columns.
 *   - '\b' moves the cursor one cell left without erasing (send "\b \b" to
 *     erase). At the start of a line it moves to the end of the line above,
 *     so erasing can go back across a wrapped line.
 *   - Moving below the last row scrolls everything up one row and clears
 *     the last row.
 *
 * Pure computation with no hardware access, also compiled into the host-side
 * unit tests (tests/unit/test_text_grid.c).
 */
#ifndef AUREON_DRIVERS_VIDEO_TEXT_GRID_H
#define AUREON_DRIVERS_VIDEO_TEXT_GRID_H

#include <stdbool.h>
#include <stdint.h>

#define TEXT_GRID_TAB_WIDTH 8

struct text_grid {
    char *cells; /* columns * rows, row by row */
    uint32_t columns;
    uint32_t rows;
    uint32_t cursor_x; /* 0 .. columns: columns means "wrap before the next character" */
    uint32_t cursor_y; /* 0 .. rows - 1 */
    /* Draw cell (x, y), whose character changed. */
    void (*draw_cell)(void *context, uint32_t x, uint32_t y, char c);
    /* Every cell may have changed (a scroll or a clear): redraw them all. */
    void (*redraw_all)(void *context);
    void *context;
};

/*
 * Set up `grid` over `cells` (columns * rows bytes), fill it with spaces,
 * put the cursor at the top left and call redraw_all. Returns false, doing
 * nothing, if either dimension is 0.
 */
bool text_grid_init(struct text_grid *grid, char *cells, uint32_t columns, uint32_t rows,
                    void (*draw_cell)(void *context, uint32_t x, uint32_t y, char c),
                    void (*redraw_all)(void *context), void *context);

/* Write one character, as described above. */
void text_grid_putc(struct text_grid *grid, char c);

/* The character in cell (x, y), or '\0' outside the grid. */
char text_grid_cell(const struct text_grid *grid, uint32_t x, uint32_t y);

/* Fill the grid with spaces, cursor to the top left, and redraw. */
void text_grid_clear(struct text_grid *grid);

#endif /* AUREON_DRIVERS_VIDEO_TEXT_GRID_H */
