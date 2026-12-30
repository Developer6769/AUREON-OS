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
#define WINDOW_HEIGHT_MAX 720
#define WINDOW_INPUTS     64 /* a power of 2 */

#define WINDOW_MOUSE   (-1) /* window_input.key, when it is no key */
#define WINDOW_RESIZED (-2) /* `width` and `height` changed: draw again */

struct window_input {
    int key;     /* or WINDOW_MOUSE, WINDOW_RESIZED */
    int x, y;    /* in the window */
    int buttons; /* held: 1 left, 2 right, 4 middle; 0 too when it leaves */
};

struct window_memory {
    unsigned int opened;     /* by the program: its picture is to be seen */
    unsigned int head, tail; /* inputs so far: put in, by desk; taken, by the program */
    struct window_input inputs[WINDOW_INPUTS];
    int width, height; /* of what is to be seen of `pixels`, from their top left; by desk */
    unsigned int pixels[WINDOW_HEIGHT_MAX][WINDOW_WIDTH_MAX]; /* 0x00RRGGBB */
};

/* What was drawn is to be seen. Waits while desk is behind. */
static inline void window_show(void)
{
    write("", 1); /* the NUL */
}

/* This program's window, black; NULL if it was not started by desk. */
static inline struct window_memory *window_open(void)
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
    __atomic_store_n(&w->opened, 1, __ATOMIC_RELEASE);
    window_show();
    return w;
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
