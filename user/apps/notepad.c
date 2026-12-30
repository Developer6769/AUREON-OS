/*
 * user/apps/notepad.c - Notepad: a text file to write in.
 *
 *   notepad [file]
 *
 * Ctrl+N a new text, Ctrl+O open, Ctrl+S save. The mouse, or Shift and the
 * arrows, choose text for Ctrl+C, Ctrl+X and Ctrl+V; Ctrl+A chooses all of it. The
 * text and its cursor are lib/text/text_editor.c's.
 */
#include "app.h"
#include "lib/fs/path.h"
#include "lib/text/key_codes.h"
#include "lib/text/text_editor.h"

#define CELL_W 9
#define CELL_H 18
#define TOP    48 /* of the text */
#define LEFT   12

static struct text_editor editor;
static char path[PATH_MAX_LENGTH + 1]; /* empty: it has no file yet */
static struct app_scroll scroll;
static long anchor = -1; /* the chosen text is from here to the cursor; -1: none */
static int pointing;     /* the mouse is choosing */
static int first_column;
static char message[96];
static char shown_title[128];

/* Memory for the editor, which asks for a few large pieces. */
static void *take(size_t size)
{
    const long at = mmap(size + 16);
    if (at < 0) {
        return NULL;
    }
    *(size_t *)at = size + 16;
    return (char *)at + 16;
}

static void give(void *p)
{
    if (p != NULL) {
        char *at = (char *)p - 16;
        munmap(at, *(size_t *)at);
    }
}

static const char *file_name(void)
{
    const char *name = path;
    for (const char *c = path; *c != '\0'; c++) {
        name = *c == '/' ? c + 1 : name;
    }
    return path[0] == '\0' ? "Untitled" : name;
}

/* "* name - Notepad", when it changed. */
static void show_title(struct app *a)
{
    char title[128];
    const char *end = title + sizeof title;
    char *at = app_add(title, end, editor.modified ? "* " : "");
    at = app_add(at, end, file_name());
    app_add(at, end, " - Notepad");
    if (strcmp(title, shown_title) != 0) {
        copy_string(shown_title, title, sizeof shown_title);
        window_ask(a->window, "title ", title);
    }
}

static int load(const char *from)
{
    struct file_stat info;
    long error = stat(from, &info);
    if (error == 0 && info.directory) {
        error = ERR_IS_DIR;
    }
    if (error == 0 && info.size > TEXT_EDITOR_MAX) {
        copy_string(message, "It is larger than 1 MB: not opened.", sizeof message);
        return 0;
    }
    char *data = error == 0 ? take(info.size + 1) : NULL;
    if (error == 0) {
        error = data == NULL ? ERR_NO_MEMORY : read_file(from, data, info.size);
    }
    int binary = 0;
    for (long i = 0; i < error; i++) {
        binary = binary || data[i] == '\0';
    }
    if (error < 0 || binary || !text_editor_load(&editor, data, (size_t)error)) {
        copy_string(message,
                    error < 0 ? error_name(error)
                    : binary  ? "This is no text: not opened."
                              : "There is no memory for it.",
                    sizeof message);
        give(data);
        return 0;
    }
    give(data);
    copy_string(path, from, sizeof path);
    anchor = -1;
    message[0] = '\0';
    scroll.first = first_column = 0;
    return 1;
}

static int ask_path(struct app *a, const char *title, const char *button,
                    char out[PATH_MAX_LENGTH + 1])
{
    static struct app_field field;
    const char *const answers[] = {button, "Cancel"};
    char home[PATH_MAX_LENGTH + 1];
    app_field_set(&field, path[0] != '\0' ? path : home_path("/text.txt", home, sizeof home));
    return app_question(a, title, "The file:", &field, answers, 2) == 0 &&
           path_resolve(home_path("", home, sizeof home), field.text, out, PATH_MAX_LENGTH + 1);
}

/* 1 if it is saved now. */
static int save(struct app *a, int elsewhere)
{
    char to[PATH_MAX_LENGTH + 1];
    copy_string(to, path, sizeof to);
    if (elsewhere || path[0] == '\0') {
        static const char *const answers[] = {"Replace", "Cancel"};
        struct file_stat info;
        if (!ask_path(a, "Save as", "Save", to)) {
            return 0;
        }
        if (strcmp(to, path) != 0 && stat(to, &info) == 0 &&
            app_question(a, "Replace the file?", "There is one of that name already.", NULL,
                         answers, 2) != 0) {
            return 0;
        }
    }
    const long error = write_file(to, editor.text, editor.length);
    if (error < 0) {
        copy_string(message, "Not saved: ", sizeof message);
        app_add(message + strlen(message), message + sizeof message, error_name(error));
        return 0;
    }
    copy_string(path, to, sizeof path);
    editor.modified = false;
    copy_string(message, "Saved.", sizeof message);
    return 1;
}

/* Whether the text may go: it is saved, or the user says so. */
static int may_go(struct app *a)
{
    static const char *const answers[] = {"Save", "Don't save", "Cancel"};
    if (!editor.modified) {
        return 1;
    }
    const int answer = app_question(a, "Save the changes?", file_name(), NULL, answers, 3);
    return answer == 0 ? save(a, 0) : answer == 1;
}

static void start_new(struct app *a)
{
    if (may_go(a)) {
        (void)text_editor_load(&editor, "", 0);
        anchor = -1;
        path[0] = message[0] = '\0';
        scroll.first = first_column = 0;
    }
}

static void open_other(struct app *a)
{
    char from[PATH_MAX_LENGTH + 1];
    if (may_go(a) && ask_path(a, "Open", "Open", from)) {
        (void)load(from);
    }
}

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
    static const struct {
        const char *label;
        int key; /* with Ctrl */
    } commands[] = {{"New", 'N' - '@'}, {"Open", 'O' - '@'}, {"Save", 'S' - '@'}, {"Save as", 0}};
    size_t line, column;
    if (a->closing && !may_go(a)) {
        app_stay(a);
        return;
    }
    canvas_fill(&a->canvas, 0, 0, a->width, TOP - 6, a->colors->panel);
    int command = -1;
    for (int i = 0; i < 4; i++) {
        const struct rectangle r = {8 + 78 * i, 5, 74, 32};
        if (app_button(a, r, commands[i].label, APP_FLAT) ||
            (commands[i].key != 0 && a->key == commands[i].key)) {
            command = i;
        }
    }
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
    } else if (command == 0) {
        start_new(a);
    } else if (command == 1) {
        open_other(a);
    } else if (command >= 2) {
        (void)save(a, command == 3);
    }
    show_title(a);
}

int main(int argc, char **argv)
{
    text_editor_init(&editor, take, give);
    if (argc > 1) {
        static char here[PATH_MAX_LENGTH + 1] = "/", from[PATH_MAX_LENGTH + 1];
        (void)getcwd(here, sizeof here);
        if (path_resolve(here, argv[1], from, sizeof from)) {
            (void)load(from);
        }
    }
    return app_run("Notepad", page);
}
