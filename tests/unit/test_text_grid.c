/*
 * tests/unit/test_text_grid.c - Host tests for drivers/video/text_grid.c.
 *
 * The recorder below plays the owner of the grid: it keeps its own "screen"
 * built only from the draw_cell and redraw_all calls. After every write the
 * screen must equal the grid's cells and attributes, so a change the grid
 * forgot to report would show up as a difference.
 */
#include "drivers/video/text_grid.h"
#include "unit_test.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#define COLS 10
#define ROWS 3

struct recorder {
    struct text_grid *grid;
    char screen[COLS * ROWS];
    uint8_t screen_attributes[COLS * ROWS];
    unsigned int cell_draws;
    unsigned int redraws;
};

static void record_cell(void *context, uint32_t x, uint32_t y, char c, uint8_t attribute)
{
    struct recorder *r = context;
    CHECK_EQ(x < COLS && y < ROWS, true);
    if (x < COLS && y < ROWS) {
        r->screen[y * COLS + x] = c;
        r->screen_attributes[y * COLS + x] = attribute;
    }
    r->cell_draws++;
}

static void record_redraw(void *context)
{
    /* Redraw what the view shows, as fb_console.c does. */
    struct recorder *r = context;
    for (uint32_t y = 0; y < ROWS; y++) {
        for (uint32_t x = 0; x < COLS; x++) {
            text_grid_visible(r->grid, x, y, &r->screen[y * COLS + x],
                              &r->screen_attributes[y * COLS + x]);
        }
    }
    r->redraws++;
}

struct fixture {
    char cells[COLS * ROWS];
    uint8_t attributes[COLS * ROWS];
    struct text_grid grid;
    struct recorder recorder;
};

static void setup(struct fixture *f)
{
    memset(f, 0, sizeof *f);
    f->recorder.grid = &f->grid;
    CHECK_EQ(text_grid_init(&f->grid, f->cells, f->attributes, COLS, ROWS, record_cell,
                            record_redraw, &f->recorder),
             true);
}

static void write_text(struct fixture *f, const char *text)
{
    for (const char *p = text; *p != '\0'; p++) {
        text_grid_putc(&f->grid, *p);
        /* The owner's screen always matches the grid. */
        CHECK_EQ(memcmp(f->recorder.screen, f->cells, sizeof f->cells), 0);
        CHECK_EQ(memcmp(f->recorder.screen_attributes, f->attributes, sizeof f->attributes), 0);
        CHECK_EQ(f->grid.cursor_x <= COLS && f->grid.cursor_y < ROWS, true);
    }
}

/* Row `y` of the grid, with trailing spaces trimmed, must equal `expected`. */
static void check_row(const struct fixture *f, uint32_t y, const char *expected)
{
    char row[COLS + 1];
    memcpy(row, &f->cells[y * COLS], COLS);
    row[COLS] = '\0';
    for (int i = COLS - 1; i >= 0 && row[i] == ' '; i--) {
        row[i] = '\0';
    }
    if (strcmp(row, expected) != 0) {
        fprintf(stderr, "    row %u is \"%s\", expected \"%s\"\n", y, row, expected);
    }
    CHECK_EQ(strcmp(row, expected), 0);
}

static void check_cursor(const struct fixture *f, uint32_t x, uint32_t y)
{
    CHECK_EQ(f->grid.cursor_x, x);
    CHECK_EQ(f->grid.cursor_y, y);
}

static void test_init(void)
{
    struct fixture f;
    setup(&f);
    for (uint32_t y = 0; y < ROWS; y++) {
        check_row(&f, y, "");
    }
    check_cursor(&f, 0, 0);
    CHECK_EQ(f.recorder.redraws, 1);

    struct text_grid grid;
    char cells[1];
    uint8_t attributes[1];
    CHECK_EQ(text_grid_init(&grid, cells, attributes, 0, 1, record_cell, record_redraw, NULL),
             false);
    CHECK_EQ(text_grid_init(&grid, cells, attributes, 1, 0, record_cell, record_redraw, NULL),
             false);
}

static void test_text_and_newlines(void)
{
    struct fixture f;
    setup(&f);
    write_text(&f, "abc\nde");
    check_row(&f, 0, "abc");
    check_row(&f, 1, "de");
    check_cursor(&f, 2, 1);
    CHECK_EQ(f.recorder.cell_draws, 5);
    CHECK_EQ(f.recorder.redraws, 1); /* only the one from init */

    write_text(&f, "\rX");
    check_row(&f, 1, "Xe");
}

static void test_deferred_wrap(void)
{
    struct fixture f;
    setup(&f);
    /* Exactly one row wide, then a newline: no blank line in between. */
    write_text(&f, "0123456789");
    check_cursor(&f, COLS, 0);
    write_text(&f, "\nx");
    check_row(&f, 0, "0123456789");
    check_row(&f, 1, "x");

    /* Without the newline the next character wraps. */
    setup(&f);
    write_text(&f, "0123456789ab");
    check_row(&f, 0, "0123456789");
    check_row(&f, 1, "ab");
    check_cursor(&f, 2, 1);
}

static void test_scrolling(void)
{
    struct fixture f;
    setup(&f);
    write_text(&f, "one\ntwo\nthree");
    CHECK_EQ(f.recorder.redraws, 1);
    write_text(&f, "\nfour");
    CHECK_EQ(f.recorder.redraws, 2);
    check_row(&f, 0, "two");
    check_row(&f, 1, "three");
    check_row(&f, 2, "four");
    check_cursor(&f, 4, 2);

    /* Wrapping on the last row scrolls too. */
    write_text(&f, "567890xy");
    check_row(&f, 0, "three");
    check_row(&f, 1, "four567890");
    check_row(&f, 2, "xy");
}

static void test_backspace(void)
{
    struct fixture f;
    setup(&f);
    write_text(&f, "abc\b \b");
    check_row(&f, 0, "ab");
    check_cursor(&f, 2, 0);

    /* At the start of the grid it stays put. */
    write_text(&f, "\r\b");
    check_cursor(&f, 0, 0);

    /* Erasing the last column while the wrap is pending. */
    setup(&f);
    write_text(&f, "0123456789\b \b");
    check_row(&f, 0, "012345678");
    check_cursor(&f, 9, 0);

    /* Back across a wrapped line. */
    setup(&f);
    write_text(&f, "0123456789a\b \b\b \b");
    check_row(&f, 0, "012345678");
    check_row(&f, 1, "");
    check_cursor(&f, 9, 0);
}

static void test_tabs(void)
{
    struct fixture f;
    setup(&f);
    write_text(&f, "a\tb");
    CHECK_EQ(f.cells[8], 'b');
    check_cursor(&f, 9, 0);
    /* A tab near the edge stops at the edge. */
    write_text(&f, "\t");
    check_cursor(&f, COLS, 0);
    write_text(&f, "c");
    check_row(&f, 1, "c");
}

static void test_clear_and_cell(void)
{
    struct fixture f;
    setup(&f);
    write_text(&f, "hello\nworld");
    CHECK_EQ(text_grid_cell(&f.grid, 0, 1), 'w');
    CHECK_EQ(text_grid_cell(&f.grid, COLS, 0), '\0');
    CHECK_EQ(text_grid_cell(&f.grid, 0, ROWS), '\0');
    text_grid_clear(&f.grid);
    check_row(&f, 0, "");
    check_row(&f, 1, "");
    check_cursor(&f, 0, 0);
    CHECK_EQ(memcmp(f.recorder.screen, f.cells, sizeof f.cells), 0);
}

static void test_move_cursor(void)
{
    struct fixture f;
    setup(&f);
    write_text(&f, "abc\ndef");
    text_grid_move_cursor(&f.grid, 1, 0);
    check_cursor(&f, 1, 0);
    write_text(&f, "X");
    check_row(&f, 0, "aXc");
    text_grid_move_cursor(&f.grid, COLS + 5, ROWS + 5);
    check_cursor(&f, COLS - 1, ROWS - 1);
    /* The last cell of the last row: a pending wrap, no scroll yet. */
    write_text(&f, "Z");
    check_row(&f, 0, "aXc");
    CHECK_EQ(text_grid_cell(&f.grid, COLS - 1, ROWS - 1), 'Z');
    text_grid_move_cursor(&f.grid, 0, 1);
    write_text(&f, "D");
    check_row(&f, 1, "Def");
    CHECK_EQ(memcmp(f.recorder.screen, f.cells, sizeof f.cells), 0);
}

static void test_attributes(void)
{
    struct fixture f;
    setup(&f);
    CHECK_EQ(f.grid.attribute, TEXT_GRID_DEFAULT_ATTRIBUTE);
    write_text(&f, "ab");
    text_grid_set_attribute(&f.grid, 7);
    write_text(&f, "cd\nef");
    CHECK_EQ(text_grid_attribute(&f.grid, 1, 0), TEXT_GRID_DEFAULT_ATTRIBUTE);
    CHECK_EQ(text_grid_attribute(&f.grid, 2, 0), 7);
    CHECK_EQ(text_grid_attribute(&f.grid, 1, 1), 7);
    /* Cells never written keep the default. */
    CHECK_EQ(text_grid_attribute(&f.grid, 9, 0), TEXT_GRID_DEFAULT_ATTRIBUTE);
    CHECK_EQ(text_grid_attribute(&f.grid, COLS, 0), TEXT_GRID_DEFAULT_ATTRIBUTE);

    /* Scrolling moves attributes with their characters and blanks the new
     * row with the default, whatever the current attribute. */
    write_text(&f, "\ngh\nij");
    check_row(&f, 0, "ef");
    CHECK_EQ(text_grid_attribute(&f.grid, 0, 0), 7);
    CHECK_EQ(text_grid_attribute(&f.grid, 5, 2), TEXT_GRID_DEFAULT_ATTRIBUTE);
    text_grid_set_attribute(&f.grid, TEXT_GRID_DEFAULT_ATTRIBUTE);
    write_text(&f, "\nk");
    CHECK_EQ(text_grid_attribute(&f.grid, 0, 1), 7); /* "ij" moved up */
    CHECK_EQ(text_grid_attribute(&f.grid, 0, 2), TEXT_GRID_DEFAULT_ATTRIBUTE);

    /* Clearing resets every cell but keeps the current attribute. */
    text_grid_set_attribute(&f.grid, 3);
    text_grid_clear(&f.grid);
    CHECK_EQ(text_grid_attribute(&f.grid, 0, 1), TEXT_GRID_DEFAULT_ATTRIBUTE);
    write_text(&f, "x");
    CHECK_EQ(text_grid_attribute(&f.grid, 0, 0), 3);
}

static void test_random_text(void)
{
    /* Random characters, including every control character handled, keep the
     * owner's screen and the cursor consistent (checked in write_text), with
     * the attribute changing now and then. */
    struct fixture f;
    setup(&f);
    srand(1);
    const char choices[] = "abcXYZ 019\n\r\t\b";
    char text[2];
    text[1] = '\0';
    for (int i = 0; i < 20000; i++) {
        if (rand() % 50 == 0) {
            text_grid_set_attribute(&f.grid, (uint8_t)(rand() % 3));
        }
        text[0] = choices[rand() % (int)(sizeof choices - 1)];
        write_text(&f, text);
    }
}

/* The owner's screen, row `y`, trimmed, must equal `expected`. */
static void check_shown(const struct fixture *f, uint32_t y, const char *expected)
{
    char row[COLS + 1];
    memcpy(row, &f->recorder.screen[y * COLS], COLS);
    row[COLS] = '\0';
    for (int i = COLS - 1; i >= 0 && row[i] == ' '; i--) {
        row[i] = '\0';
    }
    if (strcmp(row, expected) != 0) {
        fprintf(stderr, "    shown row %u is \"%s\", expected \"%s\"\n", y, row, expected);
    }
    CHECK_EQ(strcmp(row, expected), 0);
}

static void test_scrollback(void)
{
    struct fixture f;
    setup(&f);
    char back_cells[4 * COLS];
    uint8_t back_attributes[4 * COLS];
    /* Without scrollback the view cannot move. */
    write_text(&f, "a\nb\nc\nd");
    CHECK_EQ(text_grid_scroll_view(&f.grid, 1), 0);

    text_grid_set_scrollback(&f.grid, back_cells, back_attributes, 4);
    text_grid_clear(&f.grid);
    write_text(&f, "l0\nl1\nl2\nl3\n");
    text_grid_set_attribute(&f.grid, 2);
    write_text(&f, "l4");
    text_grid_set_attribute(&f.grid, 0);
    write_text(&f, "\nl5\nl6\nl7");
    /* l0 to l4 scrolled off; the ring keeps the newest four. */
    CHECK_EQ(f.grid.scrollback_count, 4);
    check_shown(&f, 0, "l5");
    check_shown(&f, 2, "l7");

    const unsigned int redraws = f.recorder.redraws;
    CHECK_EQ(text_grid_scroll_view(&f.grid, 1), 1);
    CHECK_EQ(f.recorder.redraws, redraws + 1);
    check_shown(&f, 0, "l4");
    check_shown(&f, 1, "l5");
    check_shown(&f, 2, "l6");
    CHECK_EQ(f.recorder.screen_attributes[0], 2); /* attributes are kept too */
    CHECK_EQ(f.recorder.screen_attributes[COLS], 0);

    /* Back past the oldest row stops there. */
    CHECK_EQ(text_grid_scroll_view(&f.grid, 100), 4);
    check_shown(&f, 0, "l1");
    check_shown(&f, 1, "l2");
    check_shown(&f, 2, "l3");
    CHECK_EQ(text_grid_scroll_view(&f.grid, 1), 4);
    CHECK_EQ(f.recorder.redraws, redraws + 2); /* no move, no redraw */

    /* Forward again, not past the bottom. */
    CHECK_EQ(text_grid_scroll_view(&f.grid, -3), 1);
    check_shown(&f, 0, "l4");
    CHECK_EQ(text_grid_scroll_view(&f.grid, -100), 0);
    check_shown(&f, 0, "l5");

    /* Writing returns to the bottom first (write_text checks the screen). */
    text_grid_scroll_view(&f.grid, 2);
    write_text(&f, "!");
    CHECK_EQ(f.grid.view_offset, 0);
    check_shown(&f, 2, "l7!");

    /* A clear empties the scrollback. */
    text_grid_clear(&f.grid);
    CHECK_EQ(f.grid.scrollback_count, 0);
    CHECK_EQ(text_grid_scroll_view(&f.grid, 1), 0);
}

static void test_random_scrollback(void)
{
    /* Random text and view moves: the owner's screen always shows the view. */
    struct fixture f;
    setup(&f);
    char back_cells[5 * COLS];
    uint8_t back_attributes[5 * COLS];
    text_grid_set_scrollback(&f.grid, back_cells, back_attributes, 5);
    srand(3);
    const char choices[] = "abc \n\n\t\b";
    char text[2] = {0, 0};
    for (int i = 0; i < 20000; i++) {
        if (rand() % 4 == 0) {
            text_grid_scroll_view(&f.grid, rand() % 9 - 4);
            CHECK_EQ(f.grid.view_offset <= f.grid.scrollback_count, true);
            for (uint32_t y = 0; y < ROWS; y++) {
                for (uint32_t x = 0; x < COLS; x++) {
                    char c;
                    uint8_t a;
                    text_grid_visible(&f.grid, x, y, &c, &a);
                    CHECK_EQ(f.recorder.screen[y * COLS + x], c);
                }
            }
        } else {
            text[0] = choices[rand() % (int)(sizeof choices - 1)];
            write_text(&f, text);
        }
    }
}

int main(void)
{
    test_init();
    test_text_and_newlines();
    test_deferred_wrap();
    test_scrolling();
    test_backspace();
    test_tabs();
    test_clear_and_cell();
    test_move_cursor();
    test_attributes();
    test_random_text();
    test_scrollback();
    test_random_scrollback();
    UNIT_TEST_MAIN_END("text_grid");
}
