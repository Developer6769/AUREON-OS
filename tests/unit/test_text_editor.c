/*
 * tests/unit/test_text_editor.c - Host tests for lib/text/text_editor.c.
 */
#include "lib/text/text_editor.h"

#include "lib/text/key_codes.h"
#include "unit_test.h"

#include <stdlib.h>
#include <string.h>

static long allowed = -1; /* allocations left before failing; -1: never */
static void *test_alloc(size_t size)
{
    if (allowed == 0) {
        return NULL;
    }
    if (allowed > 0) {
        allowed--;
    }
    return malloc(size);
}

static void type(struct text_editor *editor, const char *text)
{
    for (const char *c = text; *c != '\0'; c++) {
        text_editor_key(editor, (uint8_t)*c, 10);
    }
}

static bool text_is(const struct text_editor *editor, const char *expected)
{
    const size_t length = strlen(expected);
    const bool same = editor->length == length && memcmp(editor->text, expected, length) == 0;
    if (!same) {
        fprintf(stderr, "    text is \"%.*s\", expected \"%s\"\n", (int)editor->length,
                editor->text, expected);
    }
    return same;
}

static void check_cursor(const struct text_editor *editor, size_t line, size_t column)
{
    size_t l, c;
    text_editor_cursor(editor, &l, &c);
    CHECK_EQ(l, line);
    CHECK_EQ(c, column);
}

static void test_typing(void)
{
    struct text_editor e;
    text_editor_init(&e, test_alloc, free);
    CHECK_EQ(text_editor_line_count(&e), 1);
    const char *start;
    size_t length;
    CHECK_EQ(text_editor_line(&e, 0, &start, &length), true);
    CHECK_EQ(length, 0);
    CHECK_EQ(text_editor_key(&e, 'a', 10), TEXT_EDITOR_CHANGED);
    type(&e, "bc\nde\tf");
    CHECK_EQ(text_is(&e, "abc\nde  f"), true);
    CHECK_EQ(e.modified, true);
    check_cursor(&e, 1, 5);
    CHECK_EQ(text_editor_line_count(&e), 2);
    CHECK_EQ(text_editor_line(&e, 1, &start, &length), true);
    CHECK_EQ(length, 5);
    CHECK_EQ(memcmp(start, "de  f", 5), 0);
    CHECK_EQ(text_editor_line(&e, 2, &start, &length), false);
    CHECK_EQ(text_editor_key(&e, 0x01, 10), TEXT_EDITOR_IGNORED); /* Ctrl+A */
    CHECK_EQ(text_editor_key(&e, 0x9f, 10), TEXT_EDITOR_IGNORED);

    /* Backspace across a line break, Delete at the end. */
    CHECK_EQ(text_editor_key(&e, KEY_CODE_HOME, 10), TEXT_EDITOR_MOVED);
    CHECK_EQ(text_editor_key(&e, '\b', 10), TEXT_EDITOR_CHANGED);
    CHECK_EQ(text_is(&e, "abcde  f"), true);
    check_cursor(&e, 0, 3);
    CHECK_EQ(text_editor_key(&e, KEY_CODE_END, 10), TEXT_EDITOR_MOVED);
    CHECK_EQ(text_editor_key(&e, KEY_CODE_DELETE, 10), TEXT_EDITOR_IGNORED);
    CHECK_EQ(text_editor_key(&e, KEY_CODE_END, 10), TEXT_EDITOR_IGNORED);
    CHECK_EQ(text_editor_key(&e, KEY_CODE_HOME, 10), TEXT_EDITOR_MOVED);
    CHECK_EQ(text_editor_key(&e, '\b', 10), TEXT_EDITOR_IGNORED);
    CHECK_EQ(text_editor_key(&e, KEY_CODE_LEFT, 10), TEXT_EDITOR_IGNORED);
    CHECK_EQ(text_editor_key(&e, KEY_CODE_DELETE, 10), TEXT_EDITOR_CHANGED);
    CHECK_EQ(text_is(&e, "bcde  f"), true);
    /* Tab from column 1 goes to column 4. */
    CHECK_EQ(text_editor_key(&e, KEY_CODE_RIGHT, 10), TEXT_EDITOR_MOVED);
    CHECK_EQ(text_editor_key(&e, '\t', 10), TEXT_EDITOR_CHANGED);
    CHECK_EQ(text_is(&e, "b   cde  f"), true);
    text_editor_destroy(&e);
}

static void test_moving(void)
{
    struct text_editor e;
    text_editor_init(&e, test_alloc, free);
    const char text[] = "first line\nab\n\nlonger line here\nend";
    CHECK_EQ(text_editor_load(&e, text, sizeof text - 1), true);
    CHECK_EQ(e.modified, false);
    check_cursor(&e, 0, 0);
    CHECK_EQ(text_editor_line_count(&e), 5);
    /* Up and Down keep the column through short lines. */
    for (int i = 0; i < 8; i++) {
        text_editor_key(&e, KEY_CODE_RIGHT, 10);
    }
    check_cursor(&e, 0, 8);
    CHECK_EQ(text_editor_key(&e, KEY_CODE_DOWN, 10), TEXT_EDITOR_MOVED);
    check_cursor(&e, 1, 2);
    text_editor_key(&e, KEY_CODE_DOWN, 10);
    check_cursor(&e, 2, 0);
    text_editor_key(&e, KEY_CODE_DOWN, 10);
    check_cursor(&e, 3, 8);
    text_editor_key(&e, KEY_CODE_DOWN, 10);
    check_cursor(&e, 4, 3);
    /* Down on the last line goes to its end; then nothing. */
    text_editor_key(&e, KEY_CODE_HOME, 10);
    CHECK_EQ(text_editor_key(&e, KEY_CODE_DOWN, 10), TEXT_EDITOR_MOVED);
    check_cursor(&e, 4, 3);
    CHECK_EQ(text_editor_key(&e, KEY_CODE_DOWN, 10), TEXT_EDITOR_IGNORED);
    CHECK_EQ(text_editor_key(&e, KEY_CODE_RIGHT, 10), TEXT_EDITOR_IGNORED);
    /* Pages. */
    CHECK_EQ(text_editor_key(&e, KEY_CODE_PAGE_UP, 2), TEXT_EDITOR_MOVED);
    check_cursor(&e, 2, 0);
    text_editor_key(&e, KEY_CODE_PAGE_UP, 2);
    check_cursor(&e, 0, 3); /* the goal column, from the Right that did nothing */
    CHECK_EQ(text_editor_key(&e, KEY_CODE_PAGE_UP, 2), TEXT_EDITOR_MOVED);
    check_cursor(&e, 0, 0);
    CHECK_EQ(text_editor_key(&e, KEY_CODE_PAGE_UP, 2), TEXT_EDITOR_IGNORED);
    text_editor_key(&e, KEY_CODE_PAGE_DOWN, 100);
    check_cursor(&e, 4, 3);

    /* The window follows the cursor. */
    text_editor_scroll(&e, 2);
    CHECK_EQ(e.top, 3);
    text_editor_key(&e, KEY_CODE_PAGE_UP, 100);
    text_editor_scroll(&e, 2);
    CHECK_EQ(e.top, 0);
    text_editor_key(&e, KEY_CODE_DOWN, 100);
    text_editor_scroll(&e, 2);
    CHECK_EQ(e.top, 0);

    /* Loading replaces everything. */
    CHECK_EQ(text_editor_load(&e, "x", 1), true);
    CHECK_EQ(text_is(&e, "x"), true);
    check_cursor(&e, 0, 0);
    CHECK_EQ(e.top, 0);
    text_editor_destroy(&e);
}

static void test_limits(void)
{
    struct text_editor e;
    text_editor_init(&e, test_alloc, free);
    CHECK_EQ(text_editor_load(&e, "abc", TEXT_EDITOR_MAX + 1), false);
    /* Growing past the first block, then running out of memory. */
    for (int i = 0; i < 300; i++) {
        text_editor_key(&e, 'a', 10);
    }
    CHECK_EQ(e.length, 300);
    CHECK_EQ(e.capacity, 512);
    allowed = 0;
    for (int i = 0; i < 212; i++) {
        text_editor_key(&e, 'b', 10);
    }
    CHECK_EQ(text_editor_key(&e, 'c', 10), TEXT_EDITOR_NO_MEMORY);
    CHECK_EQ(text_editor_key(&e, '\t', 10), TEXT_EDITOR_NO_MEMORY);
    CHECK_EQ(e.length, 512);
    CHECK_EQ(text_editor_load(&e, "abc", 3), true); /* fits: no allocation */
    char big[1000] = {0};
    CHECK_EQ(text_editor_load(&e, big, sizeof big), false);
    CHECK_EQ(text_is(&e, "abc"), true);
    allowed = -1;
    text_editor_destroy(&e);
}

static void test_replace(void)
{
    struct text_editor e;
    text_editor_init(&e, test_alloc, free);
    CHECK_EQ(text_editor_replace(&e, 0, 0, "one\nthree", 9), TEXT_EDITOR_CHANGED);
    check_cursor(&e, 1, 5);
    CHECK_EQ(text_editor_replace(&e, 4, 4, "two\n", 4), TEXT_EDITOR_CHANGED); /* longer */
    CHECK_EQ(text_is(&e, "one\ntwo\nthree"), true);
    check_cursor(&e, 2, 0);
    CHECK_EQ(text_editor_replace(&e, 2, 9, "X", 1), TEXT_EDITOR_CHANGED); /* shorter */
    CHECK_EQ(text_is(&e, "onXhree"), true);
    check_cursor(&e, 0, 3);
    CHECK_EQ(text_editor_replace(&e, 5, 99, "", 0), TEXT_EDITOR_CHANGED); /* cut at the end */
    CHECK_EQ(text_is(&e, "onXhr"), true);
    CHECK_EQ(e.modified, true);
    static char big[TEXT_EDITOR_MAX];
    CHECK_EQ(text_editor_replace(&e, 0, 4, big, sizeof big), TEXT_EDITOR_NO_MEMORY);
    CHECK_EQ(text_is(&e, "onXhr"), true);
    CHECK_EQ(text_editor_replace(&e, 0, 5, big, sizeof big), TEXT_EDITOR_CHANGED);
    CHECK_EQ(e.length, TEXT_EDITOR_MAX);
    text_editor_destroy(&e);
}

int main(void)
{
    test_replace();
    test_typing();
    test_moving();
    test_limits();
    UNIT_TEST_MAIN_END("text_editor");
}
