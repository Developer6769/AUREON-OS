/*
 * kernel/edit.c - A full-screen text editor. See edit.h.
 */
#include "kernel/edit.h"

#include "drivers/video/fb_console.h"
#include "kernel/console.h"
#include "lib/format.h"
#include "lib/ramfs.h"
#include "lib/text_editor.h"
#include "mm/kheap.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CTRL_Q 0x11
#define CTRL_S 0x13
#define ESC    0x1b

/* The screen without a framebuffer: a classic serial terminal. */
#define SERIAL_COLUMNS 80
#define SERIAL_ROWS    24

struct session {
    struct text_editor text;
    struct ramfs *fs;
    struct ramfs_node *from;
    const char *path;
    uint32_t columns;
    uint32_t rows;       /* of text, the status bar not counted */
    const char *message; /* shown in the status bar until the next key */
    bool quit_warned;    /* Ctrl+Q once with unsaved changes */
};

static size_t text_length(const char *s)
{
    size_t n = 0;
    while (s[n] != '\0') {
        n++;
    }
    return n;
}

/* Write `length` bytes of `text`, then spaces to `width` columns. */
static void write_padded(const char *text, size_t length, size_t width)
{
    for (size_t i = 0; i < width; i++) {
        char c = i < length ? text[i] : ' ';
        console_putc(c >= ' ' && c <= '~' ? c : '?');
    }
}

static void draw_status(struct session *s, size_t line, size_t column)
{
    char bar[256];
    size_t length = 0;
    const char *parts[8];
    size_t count = 0;
    char line_text[FORMAT_DEC_U64_BUFFER_SIZE];
    char column_text[FORMAT_DEC_U64_BUFFER_SIZE];
    format_dec_u64(line_text, sizeof line_text, line + 1);
    format_dec_u64(column_text, sizeof column_text, column + 1);
    parts[count++] = " ";
    parts[count++] = s->path;
    parts[count++] = s->text.modified ? " [modified]  line " : "  line ";
    parts[count++] = line_text;
    parts[count++] = ", col ";
    parts[count++] = column_text;
    parts[count++] = "   ";
    parts[count++] = s->message != NULL ? s->message : "^S save  ^Q quit";
    for (size_t i = 0; i < count; i++) {
        for (const char *c = parts[i]; *c != '\0' && length < sizeof bar; c++) {
            bar[length++] = *c;
        }
    }
    console_move_cursor(0, s->rows);
    console_set_prompt(true);
    write_padded(bar, length, s->columns);
    console_set_prompt(false);
}

static void draw(struct session *s)
{
    text_editor_scroll(&s->text, s->rows);
    size_t line, column;
    text_editor_cursor(&s->text, &line, &column);
    /* Long lines scroll sideways, all together, to keep the cursor in view. */
    const size_t left = column >= s->columns ? column - s->columns + 1 : 0;
    for (uint32_t y = 0; y < s->rows; y++) {
        const char *start;
        size_t length;
        console_move_cursor(0, y);
        if (text_editor_line(&s->text, s->text.top + y, &start, &length)) {
            if (length > left) {
                write_padded(start + left, length - left, s->columns);
            } else {
                write_padded("", 0, s->columns);
            }
        } else {
            write_padded("~", 1, s->columns);
        }
    }
    draw_status(s, line, column);
    console_move_cursor((uint32_t)(column - left), (uint32_t)(line - s->text.top));
}

static void save(struct session *s)
{
    struct ramfs_node *file;
    enum ramfs_error error = ramfs_create(s->fs, s->from, s->path, &file);
    if (error == RAMFS_OK) {
        error = ramfs_write(s->fs, file, s->text.text, s->text.length, false);
    }
    if (error == RAMFS_OK) {
        s->text.modified = false;
        s->message = "saved";
    } else {
        s->message = ramfs_error_name(error);
    }
}

void edit_file(struct ramfs *fs, struct ramfs_node *from, const char *path, char (*read_key)(void))
{
    struct session s = {.fs = fs, .from = from, .path = path};
    text_editor_init(&s.text, kmalloc, kfree);
    enum ramfs_error error;
    const struct ramfs_node *node = ramfs_lookup(fs, from, path, &error);
    if (node != NULL && node->type != RAMFS_FILE) {
        error = RAMFS_IS_DIRECTORY;
    } else if (node == NULL && error == RAMFS_NOT_FOUND) {
        error = RAMFS_OK; /* a new file; saving checks its directory */
        s.message = "new file";
    } else if (node != NULL && !text_editor_load(&s.text, node->data, node->size)) {
        error = RAMFS_NO_MEMORY;
    }
    if (error != RAMFS_OK) {
        console_write("edit: ");
        console_write(path);
        console_write(": ");
        console_write(ramfs_error_name(error));
        console_putc('\n');
        return;
    }
    s.columns = fb_console_columns();
    s.rows = fb_console_rows();
    if (s.columns == 0 || s.rows < 2) {
        s.columns = SERIAL_COLUMNS;
        s.rows = SERIAL_ROWS;
    }
    s.rows--; /* the status bar */
    if (text_length(path) > s.columns / 2) {
        s.path = "(file)";
    }

    console_clear();
    for (;;) {
        draw(&s);
        const uint8_t key = (uint8_t)read_key();
        s.message = NULL;
        if (key == CTRL_S) {
            save(&s);
        } else if (key == CTRL_Q || key == ESC) {
            if (!s.text.modified || s.quit_warned) {
                break;
            }
            s.quit_warned = true;
            s.message = "unsaved changes: ^Q again to quit, ^S to save";
            continue;
        } else if (text_editor_key(&s.text, key, s.rows) == TEXT_EDITOR_NO_MEMORY) {
            s.message = "out of memory";
        }
        s.quit_warned = false;
    }
    text_editor_destroy(&s.text);
    /* End the serial line of drawing, then start the shell's screen over. */
    console_putc('\n');
    console_clear();
}
