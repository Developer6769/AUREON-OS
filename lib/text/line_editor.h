/*
 * lib/text/line_editor.h - Editing one line of input, with history.
 *
 * The editor takes one byte per key (a character, or a KEY_CODE_* from
 * lib/text/key_codes.h) and keeps the terminal showing the line by writing to it
 * through a callback. It writes only printable characters, '\b' (move the
 * cursor one place left without erasing) and '\n', so any terminal with
 * those rules works: the framebuffer console and a serial terminal alike.
 *
 *   printable      insert at the cursor (up to LINE_EDITOR_MAX characters)
 *   '\b'           delete the character before the cursor
 *   Delete         delete the character at the cursor
 *   Left, Right    move the cursor
 *   Home, Ctrl+A   to the start of the line
 *   End, Ctrl+E    to the end of the line
 *   Up, Down       step through the history, newest first; Down past the
 *                  newest entry returns to the line being typed
 *   '\n'           finish the line; it joins the history unless it is empty
 *                  or the same as the newest entry
 *   Ctrl+C         abandon the line ("^C" is shown)
 *   Tab            complete the word at the cursor (which must be at its
 *                  end): the first from the words given to
 *                  line_editor_set_words(), the others from the
 *                  completer's candidates (file names, say; one ending in
 *                  '/' gets no space after it, and a list shows only the
 *                  part after the last '/'):
 *                  one match is completed and followed by a space; several
 *                  are extended to their longest common start, and if that
 *                  adds nothing they are listed on a line of their own and
 *                  the prompt and line are drawn again below
 *
 * Any other byte is ignored. Pure computation with no hardware access, also
 * compiled into the host-side unit tests (tests/unit/test_line_editor.c).
 */
#ifndef AUREON_LIB_LINE_EDITOR_H
#define AUREON_LIB_LINE_EDITOR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifndef LINE_EDITOR_MAX
#define LINE_EDITOR_MAX 120 /* characters in a line; /bin/sh has more */
#endif
#define LINE_EDITOR_HISTORY    16 /* lines remembered */
#define LINE_EDITOR_CANDIDATES 64 /* completions of a word other than the first */

/*
 * Candidates to complete `word` (not the first of the line) with: whole
 * words that start with it, pointers into the completer's own storage,
 * valid until it is called again. Returns how many (at most `max`).
 */
typedef size_t (*line_editor_completer)(void *context, const char *word, const char **candidates,
                                        size_t max);

enum line_editor_result {
    LINE_EDITOR_EDITING,   /* the line is not finished */
    LINE_EDITOR_DONE,      /* Enter: line_editor_line() is the line */
    LINE_EDITOR_CANCELLED, /* Ctrl+C */
};

struct line_editor {
    char line[LINE_EDITOR_MAX + 1]; /* always NUL-terminated */
    size_t length;
    size_t cursor; /* 0 .. length */
    /* A ring of past lines: the newest is at history_next - 1. */
    char history[LINE_EDITOR_HISTORY][LINE_EDITOR_MAX + 1];
    size_t history_count;
    size_t history_next;
    /* 0 while editing a new line; k while showing the k-th newest entry. */
    size_t browsing;
    /* The new line, kept while browsing the history. */
    char draft[LINE_EDITOR_MAX + 1];
    /* Words Tab completes, and the prompt to draw again after a list. */
    const char *const *words;
    size_t word_count;
    const char *prompt;
    line_editor_completer completer;
    const char *candidates[LINE_EDITOR_CANDIDATES];
    /* Called with true before the prompt is drawn again, false after. */
    void (*prompt_hook)(void *context, bool prompt);
    void (*putc)(void *context, char c);
    void *context;
};

/* Set up an editor with empty history, writing through `putc`. */
void line_editor_init(struct line_editor *editor, void (*putc)(void *context, char c),
                      void *context);

/* The words Tab completes (none at first). They must stay valid. */
void line_editor_set_words(struct line_editor *editor, const char *const *words, size_t count);

/* Complete words after the first with `completer` (none at first). */
void line_editor_set_completer(struct line_editor *editor, line_editor_completer completer);

/* Have `hook` called around each redraw of the prompt, as (context, true)
 * before it and (context, false) after: the shell uses it to color the
 * prompt. None at first. */
void line_editor_set_prompt_hook(struct line_editor *editor,
                                 void (*hook)(void *context, bool prompt));

/*
 * Start a new, empty line. `prompt` is what the caller has already written
 * before it; the editor writes it again only after listing completions.
 * The history is kept.
 */
void line_editor_start(struct line_editor *editor, const char *prompt);

/* How many lines the history holds (at most LINE_EDITOR_HISTORY). */
size_t line_editor_history_count(const struct line_editor *editor);

/* A past line: age 1 is the newest, history_count the oldest. NULL for any
 * other age. */
const char *line_editor_history(const struct line_editor *editor, size_t age);

/* Handle one key, as described above. */
enum line_editor_result line_editor_key(struct line_editor *editor, uint8_t key);

/* The line as it stands: after LINE_EDITOR_DONE, the finished line. */
const char *line_editor_line(const struct line_editor *editor);

#endif /* AUREON_LIB_LINE_EDITOR_H */
