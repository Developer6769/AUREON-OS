/*
 * tests/unit/test_line_editor.c - Host tests for lib/line_editor.c.
 *
 * The editor's output goes to a simulated terminal with the rules the
 * editor relies on: a printable character is written at the cursor (over
 * what is there, or at the end) and moves it right, '\b' moves it left
 * without erasing, '\n' ends the line. After every key the terminal must
 * show exactly the editor's line (with nothing but blanks after it) and its
 * cursor must be at the editor's cursor.
 */
#include "lib/key_codes.h"
#include "lib/line_editor.h"
#include "unit_test.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#define TERMINAL_WIDTH 512

struct terminal {
    char row[TERMINAL_WIDTH + 1];
    size_t used; /* characters written on this row */
    size_t cursor;
    char finished[TERMINAL_WIDTH + 1]; /* the row ended by the last '\n', trimmed */
    unsigned int newlines;
    bool bad_byte;
};

static void terminal_putc(void *context, char c)
{
    struct terminal *t = context;
    if (c == '\n') {
        /* Blanks left after a shorter line replaced a longer one are kept
         * out: on a terminal they are invisible. */
        size_t length = t->used;
        while (length > 0 && t->row[length - 1] == ' ') {
            length--;
        }
        memcpy(t->finished, t->row, length);
        t->finished[length] = '\0';
        t->used = 0;
        t->cursor = 0;
        t->newlines++;
    } else if (c == '\b') {
        CHECK_EQ(t->cursor > 0, true); /* the editor never backs past its start */
        if (t->cursor > 0) {
            t->cursor--;
        }
    } else if (c >= ' ' && c <= '~' && t->cursor < TERMINAL_WIDTH) {
        t->row[t->cursor++] = c;
        if (t->cursor > t->used) {
            t->used = t->cursor;
        }
    } else {
        t->bad_byte = true;
    }
}

/* The terminal row with trailing blanks removed. */
static const char *shown(const struct terminal *t)
{
    static char text[TERMINAL_WIDTH + 1];
    memcpy(text, t->row, t->used);
    size_t length = t->used;
    while (length > 0 && text[length - 1] == ' ') {
        length--;
    }
    text[length] = '\0';
    return text;
}

struct fixture {
    struct terminal terminal;
    struct line_editor editor;
};

static void setup(struct fixture *f)
{
    memset(f, 0, sizeof *f);
    line_editor_init(&f->editor, terminal_putc, &f->terminal);
    line_editor_start(&f->editor);
}

static void check_consistent(struct fixture *f)
{
    const struct line_editor *e = &f->editor;
    CHECK_EQ(f->terminal.bad_byte, false);
    CHECK_EQ(strlen(e->line), e->length);
    CHECK_EQ(e->cursor <= e->length, true);
    CHECK_EQ(e->length <= LINE_EDITOR_MAX, true);
    /* The row starts with the line, exactly, and has only blanks after it. */
    const struct terminal *t = &f->terminal;
    bool matches = t->used >= e->length && memcmp(t->row, e->line, e->length) == 0;
    for (size_t i = e->length; matches && i < t->used; i++) {
        matches = t->row[i] == ' ';
    }
    if (!matches) {
        fprintf(stderr, "    terminal shows \"%s\", line is \"%s\"\n", shown(&f->terminal),
                e->line);
    }
    CHECK_EQ(matches, true);
    CHECK_EQ(f->terminal.cursor, e->cursor);
}

/* Press each key in turn, checking after each; return the last result. */
static enum line_editor_result keys(struct fixture *f, const uint8_t *sequence, size_t count)
{
    enum line_editor_result result = LINE_EDITOR_EDITING;
    for (size_t i = 0; i < count; i++) {
        result = line_editor_key(&f->editor, sequence[i]);
        if (result == LINE_EDITOR_EDITING) {
            check_consistent(f);
        }
    }
    return result;
}

static enum line_editor_result type(struct fixture *f, const char *text)
{
    return keys(f, (const uint8_t *)text, strlen(text));
}

static void key(struct fixture *f, uint8_t k)
{
    CHECK_EQ(keys(f, &k, 1), LINE_EDITOR_EDITING);
}

static void check_line(struct fixture *f, const char *expected, size_t cursor)
{
    if (strcmp(line_editor_line(&f->editor), expected) != 0) {
        fprintf(stderr, "    line is \"%s\", expected \"%s\"\n", line_editor_line(&f->editor),
                expected);
    }
    CHECK_EQ(strcmp(line_editor_line(&f->editor), expected), 0);
    CHECK_EQ(f->editor.cursor, cursor);
}

/* Finish the line with Enter and start the next. */
static void enter(struct fixture *f, const char *expected)
{
    CHECK_EQ(type(f, "\n"), LINE_EDITOR_DONE);
    CHECK_EQ(strcmp(line_editor_line(&f->editor), expected), 0);
    /* The terminal row it ended shows the whole line. */
    CHECK_EQ(strcmp(f->terminal.finished, expected), 0);
    line_editor_start(&f->editor);
    check_consistent(f);
}

static void test_typing_and_backspace(void)
{
    struct fixture f;
    setup(&f);
    type(&f, "helo");
    check_line(&f, "helo", 4);
    type(&f, "\b\b\b");
    check_line(&f, "h", 1);
    type(&f, "\b\b\b"); /* more than there is */
    check_line(&f, "", 0);
    type(&f, "hi\t\x01\x7f\x1b"); /* Tab, Escape and DEL do nothing; Ctrl+A goes home */
    check_line(&f, "hi", 0);
    enter(&f, "hi");
}

static void test_cursor_movement_and_insertion(void)
{
    struct fixture f;
    setup(&f);
    type(&f, "echo wrld");
    key(&f, KEY_CODE_LEFT);
    key(&f, KEY_CODE_LEFT);
    key(&f, KEY_CODE_LEFT);
    check_line(&f, "echo wrld", 6);
    type(&f, "o");
    check_line(&f, "echo world", 7);
    key(&f, KEY_CODE_HOME);
    check_line(&f, "echo world", 0);
    key(&f, KEY_CODE_LEFT); /* already at the start */
    check_line(&f, "echo world", 0);
    type(&f, "x");
    key(&f, KEY_CODE_DELETE);
    check_line(&f, "xcho world", 1);
    key(&f, KEY_CODE_LEFT);
    key(&f, KEY_CODE_DELETE);
    type(&f, "e");
    key(&f, KEY_CODE_END);
    check_line(&f, "echo world", 10);
    key(&f, KEY_CODE_RIGHT); /* already at the end */
    key(&f, KEY_CODE_DELETE);
    check_line(&f, "echo world", 10);
    type(&f, "\x01"); /* Ctrl+A */
    key(&f, KEY_CODE_RIGHT);
    type(&f, "\b\x05"); /* delete the 'e', then Ctrl+E */
    check_line(&f, "cho world", 9);
    /* Enter in the middle of the line still takes all of it. */
    key(&f, KEY_CODE_HOME);
    enter(&f, "cho world");
}

static void test_ctrl_c(void)
{
    struct fixture f;
    setup(&f);
    type(&f, "version");
    key(&f, KEY_CODE_HOME);
    CHECK_EQ(type(&f, "\x03"), LINE_EDITOR_CANCELLED);
    /* The whole line stays visible, followed by ^C. */
    CHECK_EQ(strcmp(f.terminal.finished, "version^C"), 0);
    /* A cancelled line does not join the history. */
    line_editor_start(&f.editor);
    key(&f, KEY_CODE_UP);
    check_line(&f, "", 0);
}

static void test_full_line(void)
{
    struct fixture f;
    setup(&f);
    for (int i = 0; i < LINE_EDITOR_MAX + 10; i++) {
        type(&f, "a");
    }
    CHECK_EQ(f.editor.length, LINE_EDITOR_MAX);
    key(&f, KEY_CODE_HOME);
    type(&f, "b"); /* no room, even in the middle */
    CHECK_EQ(f.editor.line[0], 'a');
    type(&f, "\b"); /* at the start: nothing to delete */
    key(&f, KEY_CODE_DELETE);
    type(&f, "b");
    CHECK_EQ(f.editor.line[0], 'b');
    CHECK_EQ(f.editor.length, LINE_EDITOR_MAX);
}

static void test_history(void)
{
    struct fixture f;
    setup(&f);
    /* Nothing to recall yet. */
    key(&f, KEY_CODE_UP);
    key(&f, KEY_CODE_DOWN);
    check_line(&f, "", 0);

    type(&f, "first");
    enter(&f, "first");
    type(&f, "second command");
    enter(&f, "second command");
    enter(&f, ""); /* an empty line is not remembered */
    type(&f, "second command");
    enter(&f, "second command"); /* nor a repeat of the newest */
    type(&f, "x");
    enter(&f, "x");

    type(&f, "draft");
    key(&f, KEY_CODE_LEFT);
    key(&f, KEY_CODE_UP);
    check_line(&f, "x", 1);
    key(&f, KEY_CODE_UP); /* a longer line replaces a shorter one */
    check_line(&f, "second command", 14);
    key(&f, KEY_CODE_UP); /* and a shorter one blanks the rest */
    check_line(&f, "first", 5);
    key(&f, KEY_CODE_UP); /* there is no older entry */
    check_line(&f, "first", 5);
    key(&f, KEY_CODE_DOWN);
    key(&f, KEY_CODE_DOWN);
    check_line(&f, "x", 1);
    key(&f, KEY_CODE_DOWN); /* back to what was being typed */
    check_line(&f, "draft", 5);
    key(&f, KEY_CODE_DOWN);
    check_line(&f, "draft", 5);

    /* A recalled line can be edited and entered; it becomes the newest. */
    key(&f, KEY_CODE_UP);
    key(&f, KEY_CODE_UP);
    type(&f, "\b\b\b\b\b\b\bline"); /* "command" is 7 characters */
    enter(&f, "second line");
    key(&f, KEY_CODE_UP);
    check_line(&f, "second line", 11);
    key(&f, KEY_CODE_UP);
    check_line(&f, "x", 1);
}

static void test_history_keeps_the_newest(void)
{
    struct fixture f;
    setup(&f);
    char text[16];
    for (int i = 0; i < LINE_EDITOR_HISTORY + 5; i++) {
        snprintf(text, sizeof text, "cmd%d", i);
        type(&f, text);
        enter(&f, text);
    }
    for (int i = LINE_EDITOR_HISTORY + 4; i >= 5; i--) {
        key(&f, KEY_CODE_UP);
        snprintf(text, sizeof text, "cmd%d", i);
        check_line(&f, text, strlen(text));
    }
    key(&f, KEY_CODE_UP); /* the 16 newest only */
    check_line(&f, "cmd5", 4);
}

static void test_random_keys(void)
{
    /* Random keys keep the terminal and the editor in step (checked after
     * every key) and stay within the buffers (checked by the sanitizers). */
    struct fixture f;
    setup(&f);
    srand(7);
    const uint8_t choices[] = {'a',
                               'b',
                               'Z',
                               ' ',
                               '~',
                               '\b',
                               KEY_CODE_LEFT,
                               KEY_CODE_RIGHT,
                               KEY_CODE_HOME,
                               KEY_CODE_END,
                               KEY_CODE_DELETE,
                               KEY_CODE_UP,
                               KEY_CODE_DOWN,
                               0x01,
                               0x05,
                               '\n',
                               0x03,
                               0xff,
                               0x00};
    for (int i = 0; i < 200000; i++) {
        uint8_t k = choices[rand() % (int)sizeof choices];
        if (k == 'a' && rand() % 4 == 0) {
            /* Long runs, to reach the length limit now and then. */
            for (int j = 0; j < 40; j++) {
                keys(&f, &k, 1);
            }
            continue;
        }
        if (keys(&f, &k, 1) != LINE_EDITOR_EDITING) {
            line_editor_start(&f.editor);
            check_consistent(&f);
        }
    }
}

int main(void)
{
    test_typing_and_backspace();
    test_cursor_movement_and_insertion();
    test_ctrl_c();
    test_full_line();
    test_history();
    test_history_keeps_the_newest();
    test_random_keys();
    UNIT_TEST_MAIN_END("line_editor");
}
