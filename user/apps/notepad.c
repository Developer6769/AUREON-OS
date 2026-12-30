/*
 * user/apps/notepad.c - Notepad: a text file to write in.
 *
 *   notepad [file]
 *
 * Ctrl+N a new text, Ctrl+O open, Ctrl+S save. The mouse, or Shift and the
 * arrows, choose text for Ctrl+C, Ctrl+X and Ctrl+V; Ctrl+A chooses all of it. The
 * text and its cursor are lib/text/text_editor.c's.
 */
#include "document.h"
#include "lib/text/key_codes.h"
#include "lib/text/text_editor.h"

#define CELL_W 9
#define CELL_H 18
#define TOP    48 /* of the text */
#define LEFT   12

static struct text_editor editor;
static struct app_scroll scroll;
static long anchor = -1; /* the chosen text is from here to the cursor; -1: none */
static int pointing;     /* the mouse is choosing */
static int first_column;

static const char *load(const char *data, size_t size)
{
    anchor = -1;
    scroll.first = first_column = 0;
    return text_editor_load(&editor, data, size) ? NULL : "There is no memory for it.";
}

static const char *bytes(size_t *size)
{
    *size = editor.length;
    return editor.text == NULL ? "" : editor.text;
}

static struct document document = {.program = "Notepad",
                                   .ending = ".txt",
                                   .modified = &editor.modified,
                                   .load = load,
                                   .bytes = bytes};
#define message document.message

/* Whether text is chosen: [*from, *to). */
static int selection(size_t *from, size_t *to)
{
    const size_t other = anchor < 0 ? editor.cursor : (size_t)anchor;
    *from = other < editor.cursor ? other : editor.cursor;
    *to = other < editor.cursor ? editor.cursor : other;
    return *from != *to;
}

/* Put `size` bytes in place of what is chosen, or at the cursor. */
static void put_in(const char *bytes, size_t size)
{
    size_t from, to;
    (void)selection(&from, &to);
    if (text_editor_replace(&editor, from, to, bytes, size) == TEXT_EDITOR_NO_MEMORY) {
        copy_string(message, "There is no memory for more.", sizeof message);
        return;
    }
    anchor = -1;
    message[0] = '\0';
}

static void copy_chosen(struct app *a, int cut)
{
    size_t from, to;
    if (!selection(&from, &to)) {
        return;
    }
    if (!app_copy(a, editor.text + from, to - from)) {
        copy_string(message, "Too much to copy: 64 KB at most.", sizeof message);
    } else if (cut) {
        put_in("", 0);
    }
}

static void type_key(struct app *a, int rows)
{
    const int key = a->key == '\r' ? '\n' : a->key;
    const char *copied;
    size_t from, to;
    const int chosen = selection(&from, &to);
    switch (key) {
    case APP_KEY_ALL:
        anchor = 0;
        editor.cursor = editor.length;
        return;
    case APP_KEY_COPY:
    case APP_KEY_CUT:
        copy_chosen(a, key == APP_KEY_CUT);
        return;
    case APP_KEY_PASTE:
        to = app_copied(a, &copied);
        put_in(copied, to);
        return;
    default:
        break;
    }
    const int moves = key >= KEY_CODE_UP && key <= KEY_CODE_PAGE_DOWN && key != KEY_CODE_DELETE;
    if (moves) {
        anchor = !a->shift ? -1 : anchor < 0 ? (long)editor.cursor : anchor;
    } else if (chosen && (key == '\b' || key == KEY_CODE_DELETE)) {
        put_in("", 0);
        return;
    } else if (chosen && (key == '\n' || key == '\t' || (key >= ' ' && key < 127))) {
        put_in("", 0); /* and the key in its place */
    }
    const enum text_editor_result result = text_editor_key(&editor, (uint8_t)key, (size_t)rows);
    if (result == TEXT_EDITOR_NO_MEMORY) {
        copy_string(message, "There is no memory for more.", sizeof message);
    } else if (result != TEXT_EDITOR_IGNORED) {
        message[0] = '\0';
    }
    if (!moves) {
        anchor = -1;
    }
}

static void show_menu(struct app *a)
{
    static const char *const items[] = {"Cut", "Copy", "Paste", "Choose all"};
    static const int keys[] = {APP_KEY_CUT, APP_KEY_COPY, APP_KEY_PASTE, APP_KEY_ALL};
    const int item = app_menu(a, items, 4);
    if (item >= 0) {
        a->key = keys[item];
        type_key(a, 1);
        a->key = 0;
    }
}

/* Put the cursor where the mouse is. */
static void point(struct app *a)
{
    const char *line;
    size_t length, index = 0;
    const int row = scroll.first + (a->y < TOP ? 0 : (a->y - TOP) / CELL_H);
    const int column = first_column + (a->x - LEFT + CELL_W / 2) / CELL_W;
    const size_t count = text_editor_line_count(&editor);
    index = (size_t)row < count ? (size_t)row : count - 1;
    if (text_editor_line(&editor, index, &line, &length)) {
        const size_t at = column < 0 ? 0 : (size_t)column;
        editor.cursor = (size_t)(line - editor.text) + (at < length ? at : length);
        editor.goal_column = at < length ? at : length;
    }
}

static void show_text(struct app *a, int rows, int columns)
{
    size_t line, column;
    text_editor_cursor(&editor, &line, &column);
    for (int row = 0; row < rows; row++) {
        const char *text;
        size_t length;
        if (!text_editor_line(&editor, (size_t)(scroll.first + row), &text, &length)) {
            break;
        }
        size_t from, to;
        const size_t start = (size_t)(text - editor.text);
        if (selection(&from, &to) && from <= start + length && to > start) {
            /* The end of a line that is chosen is seen as half a character. */
            const long left = (from > start ? (long)(from - start) : 0) - first_column;
            const long right =
                (to > start + length ? (long)length : (long)(to - start)) - first_column;
            const int x = LEFT + (int)(left < 0 ? 0 : left) * CELL_W;
            const int end = LEFT + (int)(right > columns ? columns : right) * CELL_W +
                            (to > start + length ? CELL_W / 2 : 0);
            canvas_fill(&a->canvas, x, TOP + row * CELL_H, end > x ? end - x : 0, CELL_H,
                        a->colors->chosen);
        }
        for (int i = 0; i < columns && (size_t)(first_column + i) < length; i++) {
            const char c = text[first_column + i];
            if (c != ' ' && c != '\t' && c != '\r') {
                canvas_char(&a->canvas, app_fixed, LEFT + i * CELL_W, TOP + row * CELL_H,
                            c > ' ' && c < 127 ? c : '?', a->colors->text);
            }
        }
        const int at = (int)column - first_column;
        if ((size_t)(scroll.first + row) == line && at >= 0 && at <= columns) {
            canvas_fill(&a->canvas, LEFT + at * CELL_W, TOP + row * CELL_H, 2, CELL_H,
                        a->colors->accent);
        }
    }
}

static void page(struct app *a)
{
    const int rows = (a->height - TOP - 30) / CELL_H > 0 ? (a->height - TOP - 30) / CELL_H : 1;
    const int columns = (a->width - LEFT - 20) / CELL_W;
    const struct rectangle area = {0, TOP, a->width, a->height - TOP - 28};
    size_t line, column;
    if (document_stays(a, &document)) {
        return;
    }
    canvas_fill(&a->canvas, 0, 0, a->width, TOP - 6, a->colors->panel);
    const int command = document_bar(a);
    if (command < 0 && a->key != 0) {
        type_key(a, rows);
    }
    const int inside = a->x >= 0 && a->x < a->width - 12 && a->y >= TOP && a->y < area.y + area.h;
    if (a->pressed && inside) {
        point(a);
        anchor = (long)editor.cursor;
        pointing = 1;
    } else if (!a->held) {
        pointing = 0;
    } else if (pointing && inside) {
        point(a);
    }
    text_editor_cursor(&editor, &line, &column);
    if (a->key != 0) { /* only a key brings the cursor into view, not the wheel */
        scroll.first = (int)line < scroll.first           ? (int)line
                       : (int)line >= scroll.first + rows ? (int)line - rows + 1
                                                          : scroll.first;
        first_column = (int)column < first_column             ? (int)column
                       : (int)column > first_column + columns ? (int)column - columns
                                                              : first_column;
    }
    app_scroll(a, &scroll, area, (int)text_editor_line_count(&editor), rows);
    show_text(a, rows, columns);
    canvas_fill(&a->canvas, 0, a->height - 26, a->width, 26, a->colors->panel);
    char where[80], *at = app_add(where, where + sizeof where, "Line ");
    at = app_number(at, line + 1);
    at = app_add(at, where + sizeof where, ", column ");
    at = app_number(at, column + 1);
    at = app_add(at, where + sizeof where, "    ");
    at = app_number(at, editor.length);
    app_add(at, where + sizeof where, " characters");
    app_text(a, app_small, LEFT, a->height - 20, 330, where, a->colors->dim);
    app_text(a, app_small, 360, a->height - 20, a->width - 370, message, a->colors->text);
    if (a->right && inside) {
        show_menu(a);
    }
    document_do(a, &document, command);
}

int main(int argc, char **argv)
{
    text_editor_init(&editor, document_take, document_give);
    document_start(&document, argc, argv);
    return app_run("Notepad", page);
}
