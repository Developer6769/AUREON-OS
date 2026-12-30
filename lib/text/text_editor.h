/*
 * lib/text/text_editor.h - The text and cursor of a full-screen text editor.
 *
 * The text is one run of bytes with '\n' between lines; the cursor is an
 * offset into it. Keys (characters, and the codes of lib/text/key_codes.h) edit
 * the text or move the cursor; Up and Down keep the column the cursor was
 * last moved to by other keys, as most editors do. Tab inserts spaces to the
 * next multiple of TEXT_EDITOR_TAB_WIDTH columns.
 *
 * How the text is drawn is up to the caller: text_editor_scroll() keeps the
 * cursor's line inside a window of rows, and text_editor_line() gives each
 * line to draw. Memory comes from the allocator given to text_editor_init(),
 * so the same code runs in the kernel and in the host-side unit tests
 * (tests/unit/test_text_editor.c).
 */
#ifndef AUREON_LIB_TEXT_EDITOR_H
#define AUREON_LIB_TEXT_EDITOR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define TEXT_EDITOR_TAB_WIDTH 4
#define TEXT_EDITOR_MAX       (1024u * 1024u) /* bytes of text */

struct text_editor {
    char *text;
    size_t length;
    size_t capacity;
    size_t cursor;      /* 0 .. length */
    size_t goal_column; /* where Up and Down try to put the cursor */
    size_t top;         /* the first line in the window */
    bool modified;
    void *(*alloc)(size_t size);
    void (*free)(void *pointer);
};

enum text_editor_result {
    TEXT_EDITOR_IGNORED,   /* the key does nothing here */
    TEXT_EDITOR_MOVED,     /* the cursor moved */
    TEXT_EDITOR_CHANGED,   /* the text changed */
    TEXT_EDITOR_NO_MEMORY, /* the text could not grow; nothing changed */
};

/* An empty text. */
void text_editor_init(struct text_editor *editor, void *(*alloc)(size_t), void (*free)(void *));

/* Replace the text with `size` bytes, cursor at the start, not modified.
 * False (nothing changed) if they do not fit or memory runs out. */
bool text_editor_load(struct text_editor *editor, const void *data, size_t size);

/* Free the text. */
void text_editor_destroy(struct text_editor *editor);

/* Handle one key. `page_rows` is how far PageUp and PageDown move. */
enum text_editor_result text_editor_key(struct text_editor *editor, uint8_t key, size_t page_rows);

/* Put `size` bytes in place of [from, to), which may be empty, with the cursor
 * after them. TEXT_EDITOR_NO_MEMORY (nothing changed) if they do not fit. */
enum text_editor_result text_editor_replace(struct text_editor *editor, size_t from, size_t to,
                                            const char *bytes, size_t size);

/* The cursor's line and column, from 0. */
void text_editor_cursor(const struct text_editor *editor, size_t *line, size_t *column);

/* Lines in the text: one more than its '\n' count. */
size_t text_editor_line_count(const struct text_editor *editor);

/* Line `index`: its first byte and length, '\n' left out. False past the
 * last line. */
bool text_editor_line(const struct text_editor *editor, size_t index, const char **start,
                      size_t *length);

/* Move the window of `rows` lines so the cursor's line is inside it. */
void text_editor_scroll(struct text_editor *editor, size_t rows);

#endif /* AUREON_LIB_TEXT_EDITOR_H */
