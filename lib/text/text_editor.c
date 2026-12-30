/*
 * lib/text/text_editor.c - The text and cursor of a text editor. See
 * text_editor.h.
 */
#include "lib/text/text_editor.h"

#include "lib/text/key_codes.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void text_editor_init(struct text_editor *editor, void *(*alloc)(size_t), void (*free)(void *))
{
    *editor = (struct text_editor){.alloc = alloc, .free = free};
}

void text_editor_destroy(struct text_editor *editor)
{
    if (editor->text != NULL) {
        editor->free(editor->text);
    }
    editor->text = NULL;
    editor->length = 0;
    editor->capacity = 0;
    editor->cursor = 0;
}

/* Room for at least `needed` bytes. */
static bool reserve(struct text_editor *editor, size_t needed)
{
    if (needed <= editor->capacity) {
        return true;
    }
    if (needed > TEXT_EDITOR_MAX) {
        return false;
    }
    size_t capacity = editor->capacity < 256 ? 256 : editor->capacity;
    while (capacity < needed) {
        capacity *= 2;
    }
    if (capacity > TEXT_EDITOR_MAX) {
        capacity = TEXT_EDITOR_MAX;
    }
    char *text = editor->alloc(capacity);
    if (text == NULL) {
        return false;
    }
    for (size_t i = 0; i < editor->length; i++) {
        text[i] = editor->text[i];
    }
    if (editor->text != NULL) {
        editor->free(editor->text);
    }
    editor->text = text;
    editor->capacity = capacity;
    return true;
}

bool text_editor_load(struct text_editor *editor, const void *data, size_t size)
{
    if (size > TEXT_EDITOR_MAX) {
        return false;
    }
    const size_t old_length = editor->length;
    editor->length = 0; /* nothing to copy if it has to grow */
    if (!reserve(editor, size)) {
        editor->length = old_length;
        return false;
    }
    const char *bytes = data;
    for (size_t i = 0; i < size; i++) {
        editor->text[i] = bytes[i];
    }
    editor->length = size;
    editor->cursor = 0;
    editor->goal_column = 0;
    editor->top = 0;
    editor->modified = false;
    return true;
}

/* The offset where the line holding `offset` starts. */
static size_t line_start(const struct text_editor *editor, size_t offset)
{
    while (offset > 0 && editor->text[offset - 1] != '\n') {
        offset--;
    }
    return offset;
}

/* The offset of the '\n' ending the line holding `offset`, or the length. */
static size_t line_end(const struct text_editor *editor, size_t offset)
{
    while (offset < editor->length && editor->text[offset] != '\n') {
        offset++;
    }
    return offset;
}

static size_t column_of(const struct text_editor *editor, size_t offset)
{
    return offset - line_start(editor, offset);
}

/* Put the cursor at `goal` columns into the line starting at `start`, or at
 * its end if it is shorter. */
static void move_to_column(struct text_editor *editor, size_t start, size_t goal)
{
    const size_t end = line_end(editor, start);
    editor->cursor = end - start < goal ? end : start + goal;
}

static bool insert(struct text_editor *editor, const char *bytes, size_t count)
{
    if (editor->length + count > TEXT_EDITOR_MAX || !reserve(editor, editor->length + count)) {
        return false;
    }
    for (size_t i = editor->length; i > editor->cursor; i--) {
        editor->text[i - 1 + count] = editor->text[i - 1];
    }
    for (size_t i = 0; i < count; i++) {
        editor->text[editor->cursor + i] = bytes[i];
    }
    editor->length += count;
    editor->cursor += count;
    editor->modified = true;
    return true;
}

/* Remove the byte at `offset`. */
static void erase(struct text_editor *editor, size_t offset)
{
    for (size_t i = offset; i + 1 < editor->length; i++) {
        editor->text[i] = editor->text[i + 1];
    }
    editor->length--;
    editor->modified = true;
}

/* Move up (negative) or down `lines` lines, keeping the goal column. */
static bool move_lines(struct text_editor *editor, long lines)
{
    size_t start = line_start(editor, editor->cursor);
    bool moved = false;
    for (; lines < 0 && start > 0; lines++) {
        start = line_start(editor, start - 1);
        moved = true;
    }
    for (; lines > 0; lines--) {
        const size_t end = line_end(editor, start);
        if (end == editor->length) {
            break;
        }
        start = end + 1;
        moved = true;
    }
    if (moved) {
        move_to_column(editor, start, editor->goal_column);
    }
    return moved;
}

enum text_editor_result text_editor_key(struct text_editor *editor, uint8_t key, size_t page_rows)
{
    const size_t before = editor->cursor;
    enum text_editor_result result = TEXT_EDITOR_MOVED;
    bool vertical = false;
    if (page_rows == 0) {
        page_rows = 1;
    }
    switch (key) {
    case KEY_CODE_LEFT:
        if (editor->cursor > 0) {
            editor->cursor--;
        }
        break;
    case KEY_CODE_RIGHT:
        if (editor->cursor < editor->length) {
            editor->cursor++;
        }
        break;
    case KEY_CODE_HOME:
        editor->cursor = line_start(editor, editor->cursor);
        break;
    case KEY_CODE_END:
        editor->cursor = line_end(editor, editor->cursor);
        break;
    case KEY_CODE_UP:
    case KEY_CODE_DOWN:
    case KEY_CODE_PAGE_UP:
    case KEY_CODE_PAGE_DOWN: {
        vertical = true;
        const long step = key == KEY_CODE_UP        ? -1
                          : key == KEY_CODE_DOWN    ? 1
                          : key == KEY_CODE_PAGE_UP ? -(long)page_rows
                                                    : (long)page_rows;
        if (!move_lines(editor, step)) {
            /* Already on the first or last line: go to its start or end. */
            editor->cursor =
                step < 0 ? line_start(editor, editor->cursor) : line_end(editor, editor->cursor);
        }
        break;
    }
    case '\b':
        if (editor->cursor == 0) {
            return TEXT_EDITOR_IGNORED;
        }
        editor->cursor--;
        erase(editor, editor->cursor);
        result = TEXT_EDITOR_CHANGED;
        break;
    case KEY_CODE_DELETE:
        if (editor->cursor == editor->length) {
            return TEXT_EDITOR_IGNORED;
        }
        erase(editor, editor->cursor);
        result = TEXT_EDITOR_CHANGED;
        break;
    case '\t': {
        static const char spaces[TEXT_EDITOR_TAB_WIDTH] = {' ', ' ', ' ', ' '};
        const size_t count =
            TEXT_EDITOR_TAB_WIDTH - column_of(editor, editor->cursor) % TEXT_EDITOR_TAB_WIDTH;
        if (!insert(editor, spaces, count)) {
            return TEXT_EDITOR_NO_MEMORY;
        }
        result = TEXT_EDITOR_CHANGED;
        break;
    }
    default:
        if (key != '\n' && (key < ' ' || key > '~')) {
            return TEXT_EDITOR_IGNORED;
        }
        {
            const char c = (char)key;
            if (!insert(editor, &c, 1)) {
                return TEXT_EDITOR_NO_MEMORY;
            }
        }
        result = TEXT_EDITOR_CHANGED;
        break;
    }
    if (!vertical) {
        editor->goal_column = column_of(editor, editor->cursor);
    }
    if (result == TEXT_EDITOR_MOVED && editor->cursor == before) {
        return TEXT_EDITOR_IGNORED;
    }
    return result;
}

enum text_editor_result text_editor_replace(struct text_editor *editor, size_t from, size_t to,
                                            const char *bytes, size_t size)
{
    to = to > editor->length ? editor->length : to;
    from = from > to ? to : from;
    const size_t kept = editor->length - (to - from);
    if (size > TEXT_EDITOR_MAX - kept || !reserve(editor, kept + size)) {
        return TEXT_EDITOR_NO_MEMORY;
    }
    const size_t after = editor->length - to;
    if (from + size < to) { /* what comes after moves down, or up */
        for (size_t i = 0; i < after; i++) {
            editor->text[from + size + i] = editor->text[to + i];
        }
    } else {
        for (size_t i = after; i > 0; i--) {
            editor->text[from + size + i - 1] = editor->text[to + i - 1];
        }
    }
    for (size_t i = 0; i < size; i++) {
        editor->text[from + i] = bytes[i];
    }
    editor->length = kept + size;
    editor->cursor = from + size;
    editor->goal_column = column_of(editor, editor->cursor);
    editor->modified = true;
    return TEXT_EDITOR_CHANGED;
}

void text_editor_cursor(const struct text_editor *editor, size_t *line, size_t *column)
{
    size_t lines = 0;
    for (size_t i = 0; i < editor->cursor; i++) {
        if (editor->text[i] == '\n') {
            lines++;
        }
    }
    *line = lines;
    *column = column_of(editor, editor->cursor);
}

size_t text_editor_line_count(const struct text_editor *editor)
{
    size_t lines = 1;
    for (size_t i = 0; i < editor->length; i++) {
        if (editor->text[i] == '\n') {
            lines++;
        }
    }
    return lines;
}

bool text_editor_line(const struct text_editor *editor, size_t index, const char **start,
                      size_t *length)
{
    size_t offset = 0;
    for (size_t line = 0; line < index; line++) {
        offset = line_end(editor, offset);
        if (offset == editor->length) {
            return false;
        }
        offset++;
    }
    *start = editor->text == NULL ? "" : editor->text + offset;
    *length = line_end(editor, offset) - offset;
    return true;
}

void text_editor_scroll(struct text_editor *editor, size_t rows)
{
    size_t line, column;
    text_editor_cursor(editor, &line, &column);
    if (rows == 0) {
        rows = 1;
    }
    if (line < editor->top) {
        editor->top = line;
    } else if (line >= editor->top + rows) {
        editor->top = line - rows + 1;
    }
}
