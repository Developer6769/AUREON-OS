/*
 * user/lib/app.h - What desk's applications share: a window that is drawn anew
 * after each input, with buttons, lists, text fields and questions.
 *
 *   static void page(struct app *a) { if (app_button(a, ...)) { ... } }
 *   int main(void) { return app_run("Name", page); }
 *
 * page() draws everything, and a widget says there and then whether it was used.
 * After an input that may have changed something it is called once more, without
 * the input, so that what is seen is how things are now.
 */
#ifndef AUREON_USER_APP_H
#define AUREON_USER_APP_H

#include "aureon.h"
#include "canvas.h"
#include "icons.h"
#include "window.h"

struct app_colors {
    unsigned int page, panel, field, border, text, dim, accent, on_accent, hover, chosen;
};

struct app {
    struct window_memory *window;
    struct canvas canvas;
    int width, height; /* of the window's inside */
    const struct app_colors *colors;
    void (*page)(struct app *a);
    /* The input that page() is called for. */
    int x, y;    /* the pointer; -1: not in the window */
    int held;    /* the left button is down */
    int pressed; /* it went down now; */
    int twice;   /* the second time in a row at that place */
    int right;   /* the right button went down */
    int wheel;   /* notches toward the user */
    int key;     /* 0: none */
    int shift;   /* it is an arrow or the like, with Shift */
    int tick;    /* about a second went by */
    int closing; /* the window is to be closed: app_stay() if it must not */
    int ended;   /* set this to end */
};

extern const struct text_style app_plain, app_bold, app_small, app_large, app_fixed;

/* Open the window and call page() until it is closed; main()'s value. */
int app_run(const char *name, void (*page)(struct app *a));

/* The user chose to go on, after `closing`. */
void app_stay(struct app *a);

/* Whether the pointer is in the rectangle; page() is called when that changes. */
int app_over(struct app *a, struct rectangle r);

void app_text(struct app *a, struct text_style style, int x, int y, int room, const char *text,
              unsigned int color);

enum app_look { APP_FLAT, APP_BUTTON, APP_ACCENT };

/* Whether it was pressed. */
int app_button(struct app *a, struct rectangle r, const char *label, enum app_look look);
int app_icon_button(struct app *a, struct rectangle r, enum icon icon, int chosen);

/* The bar at the right of a list in `r` that shows `shown` of `total` rows from
 * *first on, and the mouse's wheel over the list. Keeps *first in range. */
struct app_scroll {
    int first;
    int grabbed; /* the pointer in the bar's handle, + 1; 0: not held */
};
void app_scroll(struct app *a, struct app_scroll *s, struct rectangle r, int total, int shown);

/* A line of text to edit. */
struct app_field {
    char text[256];
    int cursor, from; /* `from`: the first character seen */
};
void app_field_set(struct app_field *f, const char *text);
/* Takes the keys if `focused`, Ctrl+C and Ctrl+X for all of it; 1 when Enter was pressed. */
int app_field(struct app *a, struct rectangle r, struct app_field *f, int focused);

/* Ask over the page: which of up to 3 answers, the first with Enter, Tab goes to the next; -1 with
 * Esc. With a field, that is filled in too. */
int app_question(struct app *a, const char *title, const char *text, struct app_field *f,
                 const char *const answers[], int count);

/* A menu where the pointer is: which of `items` was chosen; -1: none. */
int app_menu(struct app *a, const char *const items[], int count);

/* What Ctrl+C and Ctrl+V are about: 0 if it is too long to copy; the length of
 * what was copied last, anywhere. */
int app_copy(struct app *a, const char *text, size_t length);
size_t app_copied(struct app *a, const char **text);
#define APP_KEY_ALL   ('A' - '@')
#define APP_KEY_COPY  ('C' - '@')
#define APP_KEY_PASTE ('V' - '@')
#define APP_KEY_CUT   ('X' - '@')

/* Texts: `number` in decimal at `out`, whose end is returned. */
char *app_number(char *out, unsigned long number);
/* `text` at `out`, before `end`; the new end. */
char *app_add(char *out, const char *end, const char *text);

#endif /* AUREON_USER_APP_H */
