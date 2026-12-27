/*
 * lib/text/line_editor.c - Editing one line of input, with history. See
 * line_editor.h.
 *
 * The terminal's cursor always matches `cursor`, and the terminal shows the
 * line's characters with blanks after them. Every change keeps that true by
 * redrawing from the change to the end of the line and moving back.
 */
#include "lib/text/line_editor.h"

#include "lib/text/key_codes.h"

#include <stddef.h>
#include <stdint.h>

#define CHAR_CTRL_A 0x01
#define CHAR_CTRL_C 0x03
#define CHAR_CTRL_E 0x05

static void put(struct line_editor *editor, char c)
{
    editor->putc(editor->context, c);
}

static void put_repeated(struct line_editor *editor, char c, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        put(editor, c);
    }
}

/* Print the line from the cursor to its end, then `blanks` spaces (over
 * characters that are gone), and move the terminal cursor back. */
static void redraw_tail(struct line_editor *editor, size_t blanks)
{
    for (size_t i = editor->cursor; i < editor->length; i++) {
        put(editor, editor->line[i]);
    }
    put_repeated(editor, ' ', blanks);
    put_repeated(editor, '\b', editor->length - editor->cursor + blanks);
}

static void copy_line(char *to, const char *from)
{
    size_t i = 0;
    for (; from[i] != '\0' && i < LINE_EDITOR_MAX; i++) {
        to[i] = from[i];
    }
    to[i] = '\0';
}

static size_t line_length(const char *line)
{
    size_t length = 0;
    while (line[length] != '\0') {
        length++;
    }
    return length;
}

void line_editor_init(struct line_editor *editor, void (*putc)(void *context, char c),
                      void *context)
{
    *editor = (struct line_editor){.putc = putc, .context = context, .prompt = ""};
}

void line_editor_set_words(struct line_editor *editor, const char *const *words, size_t count)
{
    editor->words = words;
    editor->word_count = count;
}

void line_editor_set_completer(struct line_editor *editor, line_editor_completer completer)
{
    editor->completer = completer;
}

void line_editor_set_prompt_hook(struct line_editor *editor,
                                 void (*hook)(void *context, bool prompt))
{
    editor->prompt_hook = hook;
}

void line_editor_start(struct line_editor *editor, const char *prompt)
{
    editor->prompt = prompt;
    editor->line[0] = '\0';
    editor->length = 0;
    editor->cursor = 0;
    editor->browsing = 0;
}

const char *line_editor_line(const struct line_editor *editor)
{
    return editor->line;
}

/* The k-th newest history entry, 1 <= k <= history_count. */
static const char *history_entry(const struct line_editor *editor, size_t k)
{
    return editor->history[(editor->history_next + LINE_EDITOR_HISTORY - k) % LINE_EDITOR_HISTORY];
}

/* Show `text` instead of the current line, with the cursor at its end. */
static void replace_line(struct line_editor *editor, const char *text)
{
    const size_t old_length = editor->length;
    put_repeated(editor, '\b', editor->cursor);
    copy_line(editor->line, text);
    editor->length = line_length(editor->line);
    for (size_t i = 0; i < editor->length; i++) {
        put(editor, editor->line[i]);
    }
    editor->cursor = editor->length;
    /* Blank what is left of a longer old line, and come back. */
    const size_t blanks = old_length > editor->length ? old_length - editor->length : 0;
    put_repeated(editor, ' ', blanks);
    put_repeated(editor, '\b', blanks);
}

static void insert(struct line_editor *editor, char c)
{
    if (editor->length == LINE_EDITOR_MAX) {
        return;
    }
    for (size_t i = editor->length; i > editor->cursor; i--) {
        editor->line[i] = editor->line[i - 1];
    }
    editor->line[editor->cursor] = c;
    editor->line[++editor->length] = '\0';
    put(editor, c);
    editor->cursor++;
    redraw_tail(editor, 0);
}

/* Remove the character at the cursor and redraw from there. */
static void delete_at_cursor(struct line_editor *editor)
{
    for (size_t i = editor->cursor; i < editor->length; i++) {
        editor->line[i] = editor->line[i + 1]; /* the NUL moves down too */
    }
    editor->length--;
    redraw_tail(editor, 1);
}

static void move_to_end(struct line_editor *editor)
{
    while (editor->cursor < editor->length) {
        put(editor, editor->line[editor->cursor++]);
    }
}

/* Whether `word` starts with the first `length` characters of `prefix`. */
static int starts_with(const char *word, const char *prefix, size_t length)
{
    for (size_t i = 0; i < length; i++) {
        if (word[i] != prefix[i]) {
            return 0;
        }
    }
    return 1;
}

/* What a match is listed as: a path's last part (with its '/' if it is a
 * directory), any other word whole. */
static const char *shown_part(const char *word)
{
    const char *start = word;
    for (const char *p = word; *p != '\0'; p++) {
        if (*p == '/' && p[1] != '\0') {
            start = p + 1;
        }
    }
    return start;
}

/* Write the matches on a line of their own, then the prompt and the line
 * again, with the cursor back where it was. */
static void list_matches(struct line_editor *editor, const char *const *words, size_t count,
                         const char *prefix, size_t prefix_length)
{
    const size_t cursor = editor->cursor;
    move_to_end(editor);
    put(editor, '\n');
    int first = 1;
    for (size_t i = 0; i < count; i++) {
        const char *word = words[i];
        if (!starts_with(word, prefix, prefix_length)) {
            continue;
        }
        if (!first) {
            put(editor, ' ');
            put(editor, ' ');
        }
        first = 0;
        for (const char *p = shown_part(word); *p != '\0'; p++) {
            put(editor, *p);
        }
    }
    put(editor, '\n');
    if (editor->prompt_hook != NULL) {
        editor->prompt_hook(editor->context, true);
    }
    for (const char *p = editor->prompt; *p != '\0'; p++) {
        put(editor, *p);
    }
    if (editor->prompt_hook != NULL) {
        editor->prompt_hook(editor->context, false);
    }
    for (size_t i = 0; i < editor->length; i++) {
        put(editor, editor->line[i]);
    }
    put_repeated(editor, '\b', editor->length - cursor);
    editor->cursor = cursor;
}

static void complete(struct line_editor *editor)
{
    /* The word that ends at the cursor (which must be at a word's end). */
    if (editor->cursor < editor->length && editor->line[editor->cursor] != ' ') {
        return;
    }
    size_t start = editor->cursor;
    while (start > 0 && editor->line[start - 1] != ' ') {
        start--;
    }
    const char *prefix = editor->line + start;
    const size_t prefix_length = editor->cursor - start;

    /* The first word from the command names; the others from the
     * completer, if there is one. */
    const char *const *words = editor->words;
    size_t count = editor->word_count;
    bool first_word = true;
    for (size_t i = 0; i < start; i++) {
        first_word &= editor->line[i] == ' ';
    }
    if (!first_word) {
        char word[LINE_EDITOR_MAX + 1];
        for (size_t i = 0; i < prefix_length; i++) {
            word[i] = prefix[i];
        }
        word[prefix_length] = '\0';
        count = editor->completer != NULL
                    ? editor->completer(editor->context, word, editor->candidates,
                                        LINE_EDITOR_CANDIDATES)
                    : 0;
        words = editor->candidates;
    }

    const char *match = NULL;
    size_t matches = 0;
    size_t common = 0; /* length of the start all matches share */
    for (size_t i = 0; i < count; i++) {
        const char *word = words[i];
        if (!starts_with(word, prefix, prefix_length)) {
            continue;
        }
        if (matches == 0) {
            match = word;
            common = line_length(word);
        } else {
            size_t shared = 0;
            while (shared < common && word[shared] == match[shared]) {
                shared++;
            }
            common = shared;
        }
        matches++;
    }
    if (matches == 0) {
        return;
    }
    for (size_t i = prefix_length; i < common; i++) {
        insert(editor, match[i]);
    }
    if (matches == 1) {
        if (common > 0 && match[common - 1] == '/') {
            return; /* a directory: more may follow */
        }
        if (editor->cursor == editor->length) {
            insert(editor, ' ');
        } else {
            put(editor, editor->line[editor->cursor++]); /* step over the space */
        }
    } else if (common == prefix_length) {
        list_matches(editor, words, count, prefix, prefix_length);
    }
}

static void remember(struct line_editor *editor)
{
    if (editor->length == 0) {
        return;
    }
    if (editor->history_count > 0) {
        const char *newest = history_entry(editor, 1);
        size_t i = 0;
        while (newest[i] != '\0' && newest[i] == editor->line[i]) {
            i++;
        }
        if (newest[i] == editor->line[i]) {
            return; /* the same as the newest entry */
        }
    }
    copy_line(editor->history[editor->history_next], editor->line);
    editor->history_next = (editor->history_next + 1) % LINE_EDITOR_HISTORY;
    if (editor->history_count < LINE_EDITOR_HISTORY) {
        editor->history_count++;
    }
}

enum line_editor_result line_editor_key(struct line_editor *editor, uint8_t key)
{
    switch (key) {
    case '\n':
        move_to_end(editor);
        put(editor, '\n');
        remember(editor);
        return LINE_EDITOR_DONE;
    case CHAR_CTRL_C:
        move_to_end(editor);
        put(editor, '^');
        put(editor, 'C');
        put(editor, '\n');
        return LINE_EDITOR_CANCELLED;
    case '\b':
        if (editor->cursor > 0) {
            put(editor, '\b');
            editor->cursor--;
            delete_at_cursor(editor);
        }
        break;
    case '\t':
        complete(editor);
        break;
    case KEY_CODE_DELETE:
        if (editor->cursor < editor->length) {
            delete_at_cursor(editor);
        }
        break;
    case KEY_CODE_LEFT:
        if (editor->cursor > 0) {
            put(editor, '\b');
            editor->cursor--;
        }
        break;
    case KEY_CODE_RIGHT:
        if (editor->cursor < editor->length) {
            put(editor, editor->line[editor->cursor++]);
        }
        break;
    case KEY_CODE_HOME:
    case CHAR_CTRL_A:
        put_repeated(editor, '\b', editor->cursor);
        editor->cursor = 0;
        break;
    case KEY_CODE_END:
    case CHAR_CTRL_E:
        move_to_end(editor);
        break;
    case KEY_CODE_UP:
        if (editor->browsing < editor->history_count) {
            if (editor->browsing == 0) {
                copy_line(editor->draft, editor->line);
            }
            editor->browsing++;
            replace_line(editor, history_entry(editor, editor->browsing));
        }
        break;
    case KEY_CODE_DOWN:
        if (editor->browsing > 0) {
            editor->browsing--;
            replace_line(editor, editor->browsing == 0 ? editor->draft
                                                       : history_entry(editor, editor->browsing));
        }
        break;
    default:
        if (key >= ' ' && key <= '~') {
            insert(editor, (char)key);
        }
        break;
    }
    return LINE_EDITOR_EDITING;
}

size_t line_editor_history_count(const struct line_editor *editor)
{
    return editor->history_count;
}

const char *line_editor_history(const struct line_editor *editor, size_t age)
{
    if (age == 0 || age > editor->history_count) {
        return NULL;
    }
    return history_entry(editor, age);
}
