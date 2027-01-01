/*
 * user/lib/rich_view.h - Text with a look (lib/office/rich.h) in a window: its
 * rows, the cursor, and the keys and the mouse that edit it.
 */
#ifndef AUREON_USER_RICH_VIEW_H
#define AUREON_USER_RICH_VIEW_H

#include "app.h"
#include "lib/office/rich.h"

struct rich_row {
    unsigned int at; /* its first character */
    int y;           /* its top, from the first row's */
    int number;      /* of a list, where the paragraph begins; else 0 */
};

struct rich_view {
    struct rich *text;
    struct rich_row *rows; /* of a part of the text, RICH_MAX + 1 at most; then where they end */
    int count;
    int x, y, w; /* the first row's place, which may be out of sight */
    int size;    /* of plain letters, in 1/64 pixel */
    unsigned int color, accent, chosen;
    long anchor; /* what is chosen is from here to the cursor; -1: nothing */
    int pen;     /* the look of what is typed next; -1: as the letter before */
    int goal;    /* where Up and Down try to stay; -1: where the cursor is */
    bool typing; /* the next letter is taken back with the last one */
    bool pointing;
};

/* Nothing is chosen, and the next change is a step of its own. */
void rich_view_reset(struct rich_view *v);

/* Find the rows of [from, to); how high they are. */
int rich_view_rows(struct rich_view *v, size_t from, size_t to);

/* With what is chosen and the cursor, if `edits`. */
void rich_view_draw(struct app *a, const struct rich_view *v, bool edits);

/* Where the cursor's row begins and ends, from the first row's top. */
void rich_view_cursor(const struct rich_view *v, int *top, int *low);

/* Whether something is chosen: [*from, *to). */
bool rich_view_chosen(const struct rich_view *v, size_t *from, size_t *to);

/* a->key, with `page` pixels for PageUp; why it was not done, or NULL. */
const char *rich_view_key(struct app *a, struct rich_view *v, int page);

/* The mouse, which is for the text if it is in `r`. */
void rich_view_mouse(struct app *a, struct rich_view *v, struct rectangle r);

/* The buttons for the looks and lists, from x on, and after them those of the
 * kinds of headings if `headings`; where they end. */
int rich_view_bar(struct app *a, struct rich_view *v, int x, int y, bool headings);

#endif /* AUREON_USER_RICH_VIEW_H */
