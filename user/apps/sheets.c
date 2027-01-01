/*
 * user/apps/sheets.c - Sheets: a spreadsheet. The file is CSV with the formulas in
 * it; what they can do is in lib/office/sheet.h.
 *
 *   sheets [file]
 *
 * Typing replaces a cell, Enter and Tab go on to the next one, a double click or
 * Ctrl+E changes what is there. Shift with the arrows, or the mouse, chooses more
 * of them; what is pasted into those fills them all, and its formulas move along.
 * Ctrl+Z takes back. A chart is a cell, =CHART(A1:B5), LINECHART or PIECHART, and is
 * seen below it; the Chart button writes one for the chosen cells.
 */
#include "chart_view.h"
#include "document.h"
#include "lib/office/sheet.h"
#include "lib/text/key_codes.h"

#define ROW_H    24
#define TOP      78 /* of the columns' names */
#define HEAD_W   46 /* the rows' numbers */
#define CHART_W  380
#define CHART_H  226
#define WIDE_MIN 84 /* a column */
#define WIDE_MAX 300
#define KEY_EDIT ('E' - '@')
#define KEY_UNDO ('Z' - '@')

static struct sheet *sheet;
static int row, column, other_row, other_column; /* the cells chosen: from the one to the other */
static int wide[SHEET_COLUMNS];
static struct app_scroll scroll;
static int first_column;
static struct app_field field; /* the cell's text */
static int editing, pointing;
static bool modified;

/* What was there before each change, the newest last. */
#define CHANGES_MAX 4096
struct change {
    short row, column;
    int step; /* of the user's: these go back together */
    char text[SHEET_TEXT];
};
static struct change *changes;
static int change_count, step, step_lost; /* one with more changes than there is room for */

/* What was copied here: as it is seen, for others, and as it was typed. */
static char *copied_shown, *copied_typed;
static size_t shown_length, typed_length; /* 0: nothing */
static int copied_row, copied_column;

static void recalculate(void)
{
    char text[SHEET_TEXT];
    sheet_calculate(sheet);
    for (int i = 0; i < SHEET_COLUMNS; i++) {
        wide[i] = WIDE_MIN;
        for (int at = 0; at < sheet->rows && wide[i] < WIDE_MAX; at++) {
            if (sheet->cells[at][i].text[0] != '\0') {
                sheet_show(sheet, at, i, text);
                const int w = canvas_text_width(app_plain, text) + 18;
                wide[i] = w > WIDE_MAX ? WIDE_MAX : w > wide[i] ? w : wide[i];
            }
        }
    }
}

static const char *load(const char *data, size_t size)
{
    row = column = other_row = other_column = first_column = scroll.first = 0;
    editing = change_count = 0;
    modified = false;
    const bool fits = sheet_read(sheet, data, size);
    recalculate();
    return fits ? NULL : "Not opened: over 26 columns, 1000 rows or 119 letters in a cell.";
}

static const char *bytes(size_t *size)
{
    static char *out;
    document_give(out);
    *size = sheet_write(sheet, NULL, 0);
    out = document_take(*size + 1);
    return out == NULL ? NULL : (sheet_write(sheet, out, *size), out);
}

static struct document document = {.program = "Sheets",
                                   .ending = ".csv",
                                   .adds_ending = true,
                                   .modified = &modified,
                                   .load = load,
                                   .bytes = bytes};

static void say(const char *text)
{
    copy_string(document.message, text, sizeof document.message);
}

/* The cells that are chosen, from the top left to the bottom right. */
struct range {
    int top, left, bottom, right;
};

static struct range chosen(void)
{
    return (struct range){
        row < other_row ? row : other_row, column < other_column ? column : other_column,
        row < other_row ? other_row : row, column < other_column ? other_column : column};
}

/* One step of the user's begins. */
static void begin_step(void)
{
    step++;
    say("");
}

static bool change(int at_row, int at_column, const char *text, size_t length)
{
    const char *before = sheet->cells[at_row][at_column].text;
    if (length >= SHEET_TEXT) {
        return false;
    }
    if (change_count == CHANGES_MAX) {
        change_count = 0; /* shortcut: what is older cannot be taken back any more */
        step_lost = step;
    }
    if (step != step_lost) {
        struct change *c = &changes[change_count++];
        c->row = (short)at_row;
        c->column = (short)at_column;
        c->step = step;
        copy_string(c->text, before, sizeof c->text);
    }
    modified = true;
    return sheet_set(sheet, at_row, at_column, text, length);
}

static void undo(void)
{
    if (change_count == 0) {
        say("There is nothing to take back.");
        return;
    }
    const int last = changes[change_count - 1].step;
    while (change_count > 0 && changes[change_count - 1].step == last) {
        const struct change *c = &changes[--change_count];
        (void)sheet_set(sheet, c->row, c->column, c->text, strlen(c->text));
        row = other_row = c->row;
        column = other_column = c->column;
    }
    modified = true;
    recalculate();
}

static void go(int to_row, int to_column, int keep)
{
    row = to_row < 0 ? 0 : to_row >= SHEET_ROWS ? SHEET_ROWS - 1 : to_row;
    column = to_column < 0 ? 0 : to_column >= SHEET_COLUMNS ? SHEET_COLUMNS - 1 : to_column;
    if (!keep) {
        other_row = row;
        other_column = column;
    }
}

static void edit(const char *text)
{
    go(row, column, 0);
    app_field_set(&field, text);
    editing = 1;
    say("");
}

/* What was typed goes into the cell; 0 if it is too long, and stays. */
static int finish(void)
{
    if (!editing) {
        return 1;
    }
    if (strlen(field.text) >= SHEET_TEXT) {
        say("A cell holds 119 letters at most.");
        return 0;
    }
    editing = 0;
    if (strcmp(field.text, sheet->cells[row][column].text) != 0) {
        begin_step();
        (void)change(row, column, field.text, strlen(field.text));
        recalculate();
    }
    return 1;
}

static void clear_chosen(void)
{
    const struct range r = chosen();
    for (int i = r.top; i <= r.bottom && i < sheet->rows; i++) {
        for (int k = r.left; k <= r.right; k++) {
            if (sheet->cells[i][k].text[0] != '\0') {
                (void)change(i, k, "", 0);
            }
        }
    }
    recalculate();
}

/* The chosen cells with tabs and line ends between them; false if it is over 64 KB. */
static bool gather(char *out, size_t *length, int typed)
{
    const struct range r = chosen();
    char text[SHEET_TEXT];
    *length = 0;
    for (int i = r.top; i <= r.bottom; i++) {
        for (int k = r.left; k <= r.right; k++) {
            if (typed) {
                copy_string(text, sheet->cells[i][k].text, sizeof text);
            } else {
                sheet_show(sheet, i, k, text);
            }
            const size_t size = strlen(text);
            if (*length + size + 1 > WINDOW_CLIP_MAX) {
                return false;
            }
            for (size_t c = 0; c < size; c++) {
                out[(*length)++] = text[c];
            }
            out[(*length)++] = k < r.right ? '\t' : '\n';
        }
    }
    (*length)--; /* no line end after the last one */
    return true;
}

static void copy(struct app *a, int cut)
{
    const struct range r = chosen();
    if (!gather(copied_typed, &typed_length, 1) || !gather(copied_shown, &shown_length, 0) ||
        !app_copy(a, copied_shown, shown_length)) {
        shown_length = 0;
        say("Too much to copy: 64 KB at most.");
        return;
    }
    copied_row = r.top;
    copied_column = r.left;
    if (cut) {
        begin_step();
        clear_chosen();
        copied_row = -1; /* what is moved still names the same cells */
    }
    say(cut ? "Cut." : "Copied.");
}

/* One pasted text into (at_row, at_column), `down` and `along` from where it was. */
static bool paste_cell(int at_row, int at_column, const char *text, size_t length, bool moves,
                       int down, int along)
{
    char typed[SHEET_TEXT], moved[SHEET_TEXT];
    if (length >= SHEET_TEXT) {
        return false;
    }
    for (size_t i = 0; i < length; i++) {
        typed[i] = text[i];
    }
    typed[length] = '\0';
    if (!sheet_shift(typed, moves ? down : 0, moves ? along : 0, moved)) {
        return false;
    }
    return change(at_row, at_column, moved, strlen(moved));
}

static void paste(struct app *a)
{
    const char *text;
    size_t length = app_copied(a, &text);
    bool own = length == shown_length && length > 0, complete = true;
    for (size_t i = 0; i < length && own; i++) {
        own = text[i] == copied_shown[i];
    }
    if (own) {
        text = copied_typed;
        length = typed_length;
    }
    if (length == 0) {
        return;
    }
    const struct range r = chosen();
    const bool moves = own && copied_row >= 0;
    int down = 0, along = 0;
    bool single = true;
    for (size_t i = 0; i < length; i++) {
        single = single && text[i] != '\t' && text[i] != '\n';
    }
    begin_step();
    if (single) { /* into every chosen one */
        for (int i = r.top; i <= r.bottom; i++) {
            for (int k = r.left; k <= r.right; k++) {
                complete &=
                    paste_cell(i, k, text, length, moves, i - copied_row, k - copied_column);
            }
        }
        recalculate();
        say(complete ? "" : "A text was too long for a cell, and left out.");
        return;
    }
    for (size_t from = 0, i = 0; i <= length; i++) {
        if (i < length && text[i] != '\t' && text[i] != '\n') {
            continue;
        }
        if (i == length && from == i) {
            break; /* after the last line's end */
        }
        if (r.top + down < SHEET_ROWS && r.left + along < SHEET_COLUMNS) {
            complete &= paste_cell(r.top + down, r.left + along, text + from, i - from, moves,
                                   r.top - copied_row, r.left - copied_column);
        } else {
            complete = complete && i == from;
        }
        along = i < length && text[i] == '\t' ? along + 1 : 0;
        down += i < length && text[i] == '\n';
        from = i + 1;
    }
    recalculate();
    say(complete ? "" : "Not all of it fits.");
}

/* "=SUM(...)" of the numbers above the cell, or left of it. */
static void add_up(void)
{
    int from = row, left = column;
    char name[8], text[32] = "=SUM(";
    const char *end = text + sizeof text;
    go(row, column, 0);
    while (from > 0 && sheet->cells[from - 1][column].value.kind == SHEET_NUMBER) {
        from--;
    }
    while (from == row && left > 0 && sheet->cells[row][left - 1].value.kind == SHEET_NUMBER) {
        left--;
    }
    if (from != row || left != column) {
        sheet_name(from, left, name);
        app_add(app_add(text + strlen(text), end, name), end, ":");
        sheet_name(from != row ? row - 1 : row, from != row ? column : column - 1, name);
        app_add(app_add(text + strlen(text), end, name), end, ")");
    }
    edit(text);
}

/* A chart of the chosen cells, in the first free cell right of them. */
static void add_chart(struct app *a)
{
    static const char *const items[] = {"Columns", "Lines", "Pie"};
    static const char *const names[] = {"=CHART(", "=LINECHART(", "=PIECHART("};
    struct range r = chosen();
    char name[8], text[40];
    int last = r.left; /* column with something in it: Ctrl+A chooses empty ones too */
    r.bottom = r.bottom >= sheet->rows && sheet->rows > r.top ? sheet->rows - 1 : r.bottom;
    for (int i = r.top; i <= r.bottom; i++) {
        for (int k = last + 1; k <= r.right; k++) {
            last = sheet->cells[i][k].text[0] != '\0' ? k : last;
        }
    }
    r.right = last;
    int to = r.right + 1;
    if (r.top == r.bottom && r.left == r.right) {
        say("Choose the cells with the numbers first, and their names.");
        return;
    }
    while (to < SHEET_COLUMNS && sheet->cells[r.top][to].text[0] != '\0') {
        to++;
    }
    if (to == SHEET_COLUMNS) {
        say("There is no free cell right of them for the chart.");
        return;
    }
    const int kind = app_menu(a, items, 3);
    if (kind < 0) {
        return;
    }
    const char *end = text + sizeof text;
    sheet_name(r.top, r.left, name);
    char *at = app_add(app_add(app_add(text, end, names[kind]), end, name), end, ":");
    sheet_name(r.bottom, r.right, name);
    app_add(app_add(at, end, name), end, ")");
    begin_step();
    (void)change(r.top, to, text, strlen(text));
    recalculate();
    go(r.top, to, 0);
    first_column = r.left; /* its numbers are to be seen too */
}

static void type_key(struct app *a, int rows)
{
    const int key = a->key;
    if (key == '\n' || key == '\r') {
        go(row + 1, column, 0);
    } else if (key == '\t') {
        go(row, column + 1, 0);
    } else if (key == KEY_CODE_UP || key == KEY_CODE_DOWN) {
        go(row + (key == KEY_CODE_UP ? -1 : 1), column, a->shift);
    } else if (key == KEY_CODE_LEFT || key == KEY_CODE_RIGHT) {
        go(row, column + (key == KEY_CODE_LEFT ? -1 : 1), a->shift);
    } else if (key == KEY_CODE_PAGE_UP || key == KEY_CODE_PAGE_DOWN) {
        go(row + (key == KEY_CODE_PAGE_UP ? -rows : rows), column, a->shift);
    } else if (key == KEY_CODE_HOME) {
        go(row, 0, a->shift);
    } else if (key == KEY_CODE_END) { /* the last one of the row with something in it */
        int last = SHEET_COLUMNS - 1;
        while (last > 0 && sheet->cells[row][last].text[0] == '\0') {
            last--;
        }
        go(row, last, a->shift);
    } else if (key == KEY_CODE_DELETE || key == '\b') {
        begin_step();
        clear_chosen();
    } else if (key == APP_KEY_ALL) {
        go(sheet->rows - 1, SHEET_COLUMNS - 1, 0);
        other_row = other_column = 0;
    } else if (key == APP_KEY_COPY || key == APP_KEY_CUT) {
        copy(a, key == APP_KEY_CUT);
    } else if (key == APP_KEY_PASTE) {
        paste(a);
    } else if (key == KEY_UNDO) {
        undo();
    } else if (key == KEY_EDIT) {
        edit(sheet->cells[row][column].text);
    } else if (key >= ' ' && key < 127) {
        const char text[2] = {(char)key, '\0'};
        edit(text);
    }
}

/* The keys and the field while a cell is typed. */
static void type_text(struct app *a, struct rectangle r)
{
    const int key = a->key;
    if (key == 27) {
        editing = 0;
    } else if (key == '\t' || key == '\n' || key == '\r') {
        if (finish()) {
            go(row + (key != '\t'), column + (key == '\t'), 0);
        }
    }
    if (!editing) {
        app_field_set(&field, sheet->cells[row][column].text);
    }
    (void)app_field(a, r, &field, editing);
}

static int column_at(int x)
{
    int at = first_column;
    for (int left = HEAD_W; at < SHEET_COLUMNS - 1 && left + wide[at] <= x; at++) {
        left += wide[at];
    }
    return at;
}

/* Bring the cell of the cursor into view. */
static void follow(const struct app *a, int rows)
{
    scroll.first = row < scroll.first           ? row
                   : row >= scroll.first + rows ? row - rows + 1
                                                : scroll.first;
    first_column = column < first_column ? column : first_column;
    for (;;) {
        int right = HEAD_W;
        for (int i = first_column; i <= column; i++) {
            right += wide[i];
        }
        if (right <= a->width - 12 || first_column == column) {
            return;
        }
        first_column++;
    }
}

/* Where the chart of a cell is: below it, and it moves with it. */
static struct rectangle place_of_chart(int at_row, int at_column)
{
    int x = HEAD_W;
    for (int i = first_column; i < at_column; i++) {
        x += wide[i];
    }
    for (int i = at_column; i < first_column; i++) {
        x -= wide[i];
    }
    return (struct rectangle){x + 4, TOP + ROW_H * (at_row - scroll.first + 2) + 4, CHART_W,
                              CHART_H};
}

/* The charts, or only which cell's is at the pointer, the last one drawn first. */
static bool charts(struct app *a, int rows, bool draw, int *at_row, int *at_column)
{
    const struct rectangle clip = a->canvas.clip,
                           area = {HEAD_W, TOP + ROW_H, a->width - 12 - HEAD_W, ROW_H * rows};
    bool found = false;
    a->canvas.clip = canvas_common(clip, area);
    for (int i = 0; i < sheet->rows; i++) {
        for (int k = 0; k < SHEET_COLUMNS; k++) {
            struct sheet_range of;
            const enum sheet_chart kind = sheet_chart(sheet, i, k, &of);
            if (kind == SHEET_NO_CHART) {
                continue;
            }
            const struct rectangle r = place_of_chart(i, k), seen = canvas_common(r, area);
            if (seen.w == 0) {
                continue;
            }
            if (draw) {
                chart_view_draw(a, sheet, kind, &of, r, i == row && k == column);
            } else if (a->x >= seen.x && a->x < seen.x + seen.w && a->y >= seen.y &&
                       a->y < seen.y + seen.h) {
                *at_row = i;
                *at_column = k;
                found = true;
            }
        }
    }
    a->canvas.clip = clip;
    return found;
}

static void draw_cells(struct app *a, int rows)
{
    const struct app_colors *c = a->colors;
    const struct range r = chosen();
    const int bottom = TOP + ROW_H * (rows + 1), right = a->width - 12;
    char text[SHEET_TEXT];
    canvas_fill(&a->canvas, 0, TOP, a->width, ROW_H, c->panel);
    canvas_fill(&a->canvas, 0, TOP, HEAD_W, bottom - TOP, c->panel);
    for (int i = 0; i < rows && scroll.first + i < SHEET_ROWS; i++) {
        const int at = scroll.first + i, y = TOP + ROW_H * (i + 1);
        *app_number(text, (unsigned long)at + 1) = '\0';
        app_text(a, app_small, HEAD_W - 8 - canvas_text_width(app_small, text), y + 5, HEAD_W, text,
                 at >= r.top && at <= r.bottom ? c->accent : c->dim);
        canvas_fill(&a->canvas, 0, y, right, 1, c->border);
    }
    for (int k = first_column, x = HEAD_W; k < SHEET_COLUMNS && x < right; x += wide[k++]) {
        const char name[2] = {(char)('A' + k), '\0'};
        app_text(a, app_small, x + wide[k] / 2 - 4, TOP + 5, 20, name,
                 k >= r.left && k <= r.right ? c->accent : c->dim);
        for (int i = 0; i < rows && scroll.first + i < SHEET_ROWS; i++) {
            const int at = scroll.first + i, y = TOP + ROW_H * (i + 1);
            const struct sheet_value *v = &sheet->cells[at][k].value;
            if (at >= r.top && at <= r.bottom && k >= r.left && k <= r.right &&
                (at != row || k != column)) {
                canvas_fill(&a->canvas, x + 1, y + 1, wide[k] - 1, ROW_H - 1, c->chosen);
            }
            if (at < sheet->rows && sheet->cells[at][k].text[0] != '\0') {
                sheet_show(sheet, at, k, text);
                const int w = canvas_text_width(app_plain, text), room = wide[k] - 12;
                const int number = v->kind == SHEET_NUMBER && w <= room;
                app_text(a, app_plain, number ? x + wide[k] - 7 - w : x + 7, y + 4, room, text,
                         v->kind == SHEET_ERROR ? 0xe84a4a : c->text);
            }
            if (at == row && k == column) {
                canvas_fill(&a->canvas, x, y, wide[k] + 1, 2, c->accent);
                canvas_fill(&a->canvas, x, y + ROW_H - 1, wide[k] + 1, 2, c->accent);
                canvas_fill(&a->canvas, x, y, 2, ROW_H, c->accent);
                canvas_fill(&a->canvas, x + wide[k] - 1, y, 2, ROW_H, c->accent);
            }
        }
        canvas_fill(&a->canvas, x, TOP, 1, bottom - TOP, c->border);
    }
}

/* What the chosen cells come to. */
static void draw_status(struct app *a)
{
    const struct range r = chosen();
    char text[120] = "", number[DECIMAL_TEXT_SIZE];
    const char *end = text + sizeof text;
    struct decimal sum = decimal_from(0);
    int count = 0;
    for (int i = r.top; i <= r.bottom && i < sheet->rows; i++) {
        for (int k = r.left; k <= r.right; k++) {
            if (sheet->cells[i][k].value.kind == SHEET_NUMBER) {
                sum = decimal_add(sum, sheet->cells[i][k].value.number);
                count++;
            }
        }
    }
    if (count > 1) {
        decimal_format(sum, number);
        char *at = app_add(app_add(text, end, "Sum "), end, number);
        decimal_format(decimal_divide(sum, decimal_from(count)), number);
        at = app_add(app_add(at, end, "    Average "), end, number);
        at = app_add(at, end, "    Numbers ");
        *app_number(at, (unsigned long)count) = '\0';
    }
    canvas_fill(&a->canvas, 0, a->height - 26, a->width, 26, a->colors->panel);
    app_text(a, app_small, 12, a->height - 20, a->width / 2 - 20, document.message,
             a->colors->text);
    app_text(a, app_small, a->width / 2, a->height - 20, a->width / 2 - 10, text, a->colors->dim);
}

static void show_menu(struct app *a)
{
    static const char *const items[] = {"Cut", "Copy", "Paste", "Clear", "Add up", "Take back"};
    static const int keys[] = {APP_KEY_CUT, APP_KEY_COPY, APP_KEY_PASTE, KEY_CODE_DELETE,
                               0,           KEY_UNDO};
    const int item = app_menu(a, items, 6);
    if (item == 4) {
        add_up();
    } else if (item >= 0) {
        a->key = keys[item];
        type_key(a, 1);
        a->key = 0;
    }
}

static void page(struct app *a)
{
    const int most = (a->height - TOP - 26) / ROW_H - 1, rows = most > 0 ? most : 1;
    const struct rectangle area = {0, TOP, a->width, ROW_H * (rows + 1)};
    const struct rectangle text = {78, 42, a->width - 88, 30};
    char name[8];
    if (a->closing && !finish()) {
        app_stay(a);
        return;
    }
    if (document_stays(a, &document)) {
        return;
    }
    canvas_fill(&a->canvas, 0, 0, a->width, TOP, a->colors->panel);
    int wanted = document_bar(a);
    if (wanted >= 0 && !finish()) {
        wanted = -1;
    }
    if (app_button(a, (struct rectangle){320, 5, 74, 32}, "Add up", APP_FLAT) && finish()) {
        add_up();
    }
    if (app_button(a, (struct rectangle){398, 5, 64, 32}, "Chart", APP_FLAT) && finish()) {
        add_chart(a);
        follow(a, rows);
    }
    const int was_editing = editing, had_key = a->key;
    if (!editing && wanted < 0 && a->key != 0) {
        type_key(a, rows);
        a->key = 0; /* it is done */
    }
    if (a->pressed && !editing && app_over(a, text)) {
        edit(sheet->cells[row][column].text);
    }
    const int inside = a->x >= HEAD_W && a->x < a->width - 12 && a->y >= TOP + ROW_H &&
                       a->y < TOP + ROW_H * (rows + 1);
    int at_row = scroll.first + (a->y - TOP) / ROW_H - 1;
    if (inside && (a->pressed || a->right) && finish()) {
        const struct range r = chosen();
        int at = column_at(a->x);
        const bool chart = charts(a, rows, false, &at_row, &at);
        if (a->pressed || at_row < r.top || at_row > r.bottom || at < r.left || at > r.right) {
            go(at_row, at, 0);
        }
        pointing = a->pressed && !chart;
        if (a->twice) {
            edit(sheet->cells[row][column].text);
        }
    } else if (!a->held) {
        pointing = 0;
    } else if (pointing && inside && !editing) {
        go(at_row, column_at(a->x), 1);
    }
    type_text(a, text);
    if (had_key != 0 || was_editing != editing) {
        follow(a, rows);
    }
    sheet_name(row, column, name);
    app_text(a, app_bold, 20, 49, 50, name, a->colors->text);
    app_scroll(a, &scroll, area, SHEET_ROWS, rows);
    draw_cells(a, rows);
    (void)charts(a, rows, true, NULL, NULL);
    draw_status(a);
    if (a->right && inside && !editing) {
        show_menu(a);
    }
    document_do(a, &document, wanted);
}

int main(int argc, char **argv)
{
    sheet = document_take(sizeof *sheet);
    changes = document_take(CHANGES_MAX * sizeof *changes);
    copied_shown = document_take(2 * WINDOW_CLIP_MAX);
    if (sheet == NULL || changes == NULL || copied_shown == NULL) {
        print("sheets: there is no memory\n");
        return 1;
    }
    copied_typed = copied_shown + WINDOW_CLIP_MAX;
    step_lost = -1;
    document_start(&document, argc, argv);
    return app_run("Sheets", page);
}
