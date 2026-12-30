/*
 * user/lib/window.h - A window in desk (user/system/desk.c) for a program.
 *
 *   struct window_memory *w = window_open();
 *   ... draw in w->pixels ...  window_show();
 *   struct window_input input;
 *   while (window_wait(w, &input)) { ... }
 *
 * desk shares a struct window_memory with each program it starts; a shell
 * lends its own to the program it waits for, whose picture then covers the
 * terminal until it ends. The two pipes that are the program's standard input
 * and output only say that there is something new in the memory, with a NUL,
 * which terminals and shells ignore. What the program prints is under the
 * picture. Neither side trusts what the other can write.
 *
 * Not stable yet: programs outside this tree must expect it to change.
 */
#ifndef AUREON_USER_WINDOW_H
#define AUREON_USER_WINDOW_H

#include "aureon.h"

#define WINDOW_WIDTH      744 /* pixels, of a new window; it can change at any time, */
#define WINDOW_HEIGHT     396
#define WINDOW_WIDTH_MAX  1280 /* up to this; a larger window is empty past it */
#define WINDOW_HEIGHT_MAX 736
#define WINDOW_INPUTS     64 /* a power of 2 */

#define WINDOW_MOUSE   (-1) /* window_input.key, when it is no key */
#define WINDOW_CHANGED (-2) /* the size or the theme changed: draw again */
#define WINDOW_TICK    (-3) /* about once a second */
#define WINDOW_CLOSE   (-4) /* for a WINDOW_APP: it is to end, or to say "stay" */

/* window_memory.opened: */
#define WINDOW_OPENED 1u
#define WINDOW_APP    2u /* takes the keys with Ctrl itself, and WINDOW_CLOSE */

#define WINDOW_REQUEST_MAX 320
#define WINDOW_CLIP_MAX    65536

struct window_input {
    int key;     /* or WINDOW_... */
    int x, y;    /* in the window; -1 when the mouse leaves it */
    int buttons; /* held: 1 left, 2 right, 4 middle; 0 too when it leaves */
    int wheel;   /* notches toward the user */
};

struct window_memory {
    unsigned int opened;     /* by the program: its picture is to be seen */
    unsigned int head, tail; /* inputs so far: put in, by desk; taken, by the program */
    struct window_input inputs[WINDOW_INPUTS];
    int width, height;   /* of what is to be seen of `pixels`, from their top left; by desk */
    int dark, wallpaper; /* what is chosen; by desk */
    /* What the program asks desk for, if desk started it itself and not a shell:
     *   title TEXT       its window's title
     *   open PATH        the folder, program or text there, in a window of its own
     *   run NAME         the program /bin/NAME, or its window if one is enough
     *   theme dark       or light
     *   wallpaper N      from 0
     *   end ID           end the program, if desk started it
     *   stay             it does not end, though it was told WINDOW_CLOSE
     *   copy             `clip`, which it filled, is what is copied now */
    unsigned int asked; /* set after `request`; 0 again when desk has read it */
    char request[WINDOW_REQUEST_MAX];
    /* What was copied last, in any window; not for what a shell started. */
    unsigned int clip_length;
    char clip[WINDOW_CLIP_MAX];
    /* In a terminal: the program that its shell waits for, 0 if none, and how
     * often Ctrl+C was pressed meanwhile, which desk counts and the shell heeds. */
    long waiting;
    unsigned int interrupts;
    unsigned int pixels[WINDOW_HEIGHT_MAX][WINDOW_WIDTH_MAX]; /* 0x00RRGGBB */
};

/* What was drawn is to be seen. Waits while desk is behind. */
static inline void window_show(void)
{
    write("", 1); /* the NUL */
}

/* This program's window, black; NULL if it was not started by desk. */
static inline struct window_memory *window_open_as(unsigned int kind)
{
    unsigned long length;
    const long address = shared(&length);
    if (address < 0 || length < sizeof(struct window_memory)) {
        return NULL;
    }
    struct window_memory *w = (struct window_memory *)address;
    /* Another program may have had it before: not its picture, nor its input. */
    for (int y = 0; y < WINDOW_HEIGHT_MAX; y++) {
        for (int x = 0; x < WINDOW_WIDTH_MAX; x++) {
            w->pixels[y][x] = 0;
        }
    }
    w->tail = __atomic_load_n(&w->head, __ATOMIC_ACQUIRE);
    __atomic_store_n(&w->opened, kind, __ATOMIC_RELEASE);
    window_show();
    return w;
}

static inline struct window_memory *window_open(void)
{
    return window_open_as(WINDOW_OPENED);
}

/* Ask desk for something, as window_memory has it. */
static inline void window_ask(struct window_memory *w, const char *what, const char *of)
{
    for (int i = 0; i < 100 && __atomic_load_n(&w->asked, __ATOMIC_ACQUIRE) != 0; i++) {
        sleep_ms(5); /* desk has not read the last one yet */
    }
    size_t n = 0;
    for (const char *c = what; *c != '\0' && n + 1 < sizeof w->request; c++) {
        w->request[n++] = *c;
    }
    for (const char *c = of; *c != '\0' && n + 1 < sizeof w->request; c++) {
        w->request[n++] = *c;
    }
    w->request[n] = '\0';
    __atomic_store_n(&w->asked, 1, __ATOMIC_RELEASE);
    window_show();
}

/* Take the picture away: for a shell, after the program it lent `w` to. */
static inline void window_close(struct window_memory *w)
{
    __atomic_store_n(&w->opened, 0, __ATOMIC_RELEASE);
    window_show();
}

/* Wait for a key, the mouse or a new size; 0 when the window is closed. */
static inline int window_wait(struct window_memory *w, struct window_input *input)
{
    const unsigned int tail = w->tail;
    while (__atomic_load_n(&w->head, __ATOMIC_ACQUIRE) == tail) {
        char some[64];
        if (read_in(some, sizeof some) <= 0) {
            return 0;
        }
    }
    *input = w->inputs[tail % WINDOW_INPUTS];
    __atomic_store_n(&w->tail, tail + 1, __ATOMIC_RELEASE);
    return 1;
}

#endif /* AUREON_USER_WINDOW_H */
