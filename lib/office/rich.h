/*
 * lib/office/rich.h - Text with a look: bold, italic, underlined, headings and
 * lists, for Writer and Slides.
 *
 * A paragraph ends with '\n', the last one too. Each character has a look: for a
 * letter RICH_BOLD and the others, for a '\n' the kind of its paragraph. All
 * changes go through rich_splice(), which is what makes them go back.
 *
 * The file is Markdown. One with something in it that would be lost here (code,
 * tables, quotes, lists in lists) is not read.
 *
 * Pure computation, also compiled into the host-side unit tests
 * (tests/unit/test_rich.c).
 */
#ifndef AUREON_LIB_RICH_H
#define AUREON_LIB_RICH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define RICH_MAX (256u * 1024u)  /* characters */
#define RICH_LOG (1024u * 1024u) /* bytes of changes that can be taken back */

#define RICH_BOLD      1u
#define RICH_ITALIC    2u
#define RICH_UNDERLINE 4u

enum rich_kind { RICH_PLAIN, RICH_H1, RICH_H2, RICH_H3, RICH_BULLET, RICH_NUMBER };

/* What to put back, the newest last. */
struct rich_log {
    size_t used;
    uint8_t bytes[RICH_LOG];
};

struct rich {    /* 2.5 MB: rich_read() makes it ready */
    size_t size; /* at least 1 */
    size_t cursor;
    unsigned int step, last_step; /* of the user's: its changes go back together */
    bool modified;
    char text[RICH_MAX];
    uint8_t look[RICH_MAX];
    struct rich_log undo, redo;
};

/* The paragraph around `at`: its first character, and its '\n'. */
size_t rich_start(const struct rich *r, size_t at);
size_t rich_end(const struct rich *r, size_t at);
enum rich_kind rich_kind(const struct rich *r, size_t at);

/* A new step of the user's begins. */
void rich_begin(struct rich *r);

/* Put `n` characters with their looks, from elsewhere, in place of [from, to).
 * False (nothing changed) if they do not fit or the last '\n' would be gone. */
bool rich_splice(struct rich *r, size_t from, size_t to, const char *text, const uint8_t *look,
                 size_t n);

/* The same for what is typed, pasted (`look` NULL: all in `bits`) or deleted: what is
 * left of two paragraphs is of the first one's kind. The cursor goes after it. */
bool rich_put(struct rich *r, size_t from, size_t to, const char *text, const uint8_t *look,
              size_t n, unsigned int bits);

/* Enter at the cursor: after a heading comes plain text, and an empty line ends a list. */
bool rich_enter(struct rich *r);

/* Whether all of [from, to) has the look; and give it to all, or take it from all. */
bool rich_has(const struct rich *r, size_t from, size_t to, unsigned int bit);
void rich_toggle(struct rich *r, size_t from, size_t to, unsigned int bit);

/* Make the paragraphs of [from, to] this kind; plain ones if they all are already. */
void rich_set_kind(struct rich *r, size_t from, size_t to, enum rich_kind kind);

/* False if there is nothing to take back, or to do again. */
bool rich_undo(struct rich *r);
bool rich_redo(struct rich *r);

/* The next place after `from` with `word`, capital letters or not, around the
 * end; r->size if there is none. */
size_t rich_find(const struct rich *r, size_t from, const char *word);

/* Where the row after the one from `start` begins, if `room` is how wide one is.
 * `advance` is how wide a character is. */
size_t rich_row(const struct rich *r, size_t start, long room,
                int (*advance)(char c, unsigned int look, enum rich_kind kind, int size), int size);

/* NULL, or why the file is not read: then there is an empty text. */
const char *rich_read(struct rich *r, const char *data, size_t size);
/* The file's size; as much of it as fits goes to `out`. */
size_t rich_write(const struct rich *r, char *out, size_t room);

#endif /* AUREON_LIB_RICH_H */
