/*
 * user/lib/document.h - The file that an application edits: New, Open, Save and
 * Save as, and the questions before changes are lost.
 *
 * In page(): document_stays() first, document_bar() where the buttons are, and
 * document_do() with what that gave when all is drawn.
 */
#ifndef AUREON_USER_DOCUMENT_H
#define AUREON_USER_DOCUMENT_H

#include "app.h"
#include "lib/fs/path.h"

#include <stdbool.h>

#define DOCUMENT_MAX (1024u * 1024u) /* bytes in a file */

struct document {
    const char *program; /* in the title */
    const char
        *ending; /* ".txt": a new file's; one for the application alone is added if left out */
    bool adds_ending;
    bool *modified;
    /* Work on this text now, which is empty for a new one. NULL, or why not: then
     * what was there may be gone. */
    const char *(*load)(const char *data, size_t size);
    /* What to save, until the next call; NULL: no memory. */
    const char *(*bytes)(size_t *size);
    char path[PATH_MAX_LENGTH + 1]; /* empty: it has no file yet */
    char message[96];               /* for the bar at the bottom */
};

/* Memory for large pieces. */
void *document_take(size_t size);
void document_give(void *p);

/* main()'s: load the file that was named, or nothing. */
void document_start(struct document *d, int argc, char **argv);

/* Whether the window was to close, and the user chose to stay: page() ends then. */
int document_stays(struct app *a, struct document *d);

/* The buttons, from (8, 5) on, 312 wide; Ctrl+N, Ctrl+O and Ctrl+S. What is wanted; -1: nothing. */
int document_bar(struct app *a);
void document_do(struct app *a, struct document *d, int wanted);

#endif /* AUREON_USER_DOCUMENT_H */
