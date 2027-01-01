/*
 * lib/office/sheet.h - A spreadsheet: cells with a text, a number or a formula.
 *
 * A formula starts with '=': numbers, "text", cells (B3, $B$3), + - * / ^ %,
 * comparisons, brackets, and SUM AVERAGE MIN MAX COUNT (which take ranges, as
 * A1:B9), ROUND ABS SQRT and IF. Numbers are lib/number/decimal.h's, so 0.1 + 0.2
 * is 0.3. What cannot be worked out shows why: #DIV/0!, #NUM!, #VALUE!, #REF!,
 * #NAME?, #LOOP!, #ERROR!. CHART LINECHART and PIECHART of one range are a
 * formula of their own: a picture of it (lib/office/chart.h).
 *
 * The file is CSV with the formulas in it, which other spreadsheets read too.
 * Pure computation, also compiled into the host-side unit tests
 * (tests/unit/test_sheet.c).
 */
#ifndef AUREON_LIB_SHEET_H
#define AUREON_LIB_SHEET_H

#include "lib/number/decimal.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SHEET_COLUMNS 26
#define SHEET_ROWS    1000
#define SHEET_TEXT    120 /* room for a cell's text, with its NUL */

enum sheet_kind { SHEET_EMPTY, SHEET_NUMBER, SHEET_WORDS, SHEET_ERROR };

struct sheet_value {
    enum sheet_kind kind;
    struct decimal number;
    const char *text; /* the words, in some cell, or the error's name */
    size_t length;
};

struct sheet_cell {
    char text[SHEET_TEXT]; /* as typed */
    struct sheet_value value;
    uint8_t state;
};

/* All zero is an empty one. */
struct sheet {
    struct sheet_cell cells[SHEET_ROWS][SHEET_COLUMNS];
    int rows;                                     /* past the last one with something in it */
    uint16_t waiting[SHEET_ROWS * SHEET_COLUMNS]; /* sheet_calculate()'s */
};

/* Put a text into a cell; control characters become spaces. False, and nothing
 * changed, if it is too long. The values are old until sheet_calculate(). */
bool sheet_set(struct sheet *s, int row, int column, const char *text, size_t length);

/* Work out every cell. */
void sheet_calculate(struct sheet *s);

/* What is seen in a cell: a plain one as it was typed. */
void sheet_show(const struct sheet *s, int row, int column, char out[SHEET_TEXT]);

/* A formula as it reads when copied so many rows and columns on: B3 moves along, $B$3
 * does not. Other texts stay. False if it gets too long. */
bool sheet_shift(const char *text, int rows, int columns, char out[SHEET_TEXT]);

/* The chart that a cell is, and the cells it names. */
enum sheet_chart { SHEET_NO_CHART, SHEET_COLUMN_CHART, SHEET_LINE_CHART, SHEET_PIE_CHART };
struct sheet_range {
    int top, left, bottom, right;
};
enum sheet_chart sheet_chart(const struct sheet *s, int row, int column, struct sheet_range *of);

/* "B3" */
void sheet_name(int row, int column, char out[8]);

/* The bytes of the file, or how many there would be if `room` is too small. */
size_t sheet_write(const struct sheet *s, char *out, size_t room);

/* All of it from a file. False, and it is empty, if the file has more rows, columns or
 * longer cells than fit, or a line's end within a cell. */
bool sheet_read(struct sheet *s, const char *data, size_t size);

#endif /* AUREON_LIB_SHEET_H */
