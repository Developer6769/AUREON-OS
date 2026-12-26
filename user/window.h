/*
 * user/window.h - A window in desk (user/desk.c) for a program.
 *
 *   struct window_memory *w = window_open();
 *   ... draw in w->pixels ...  window_show();
 *   struct window_input input;
 *   while (window_wait(w, &input)) { ... }
 *
 * desk shares a struct window_memory with each program it starts. The two
 * pipes that are the program's standard input and output only say that there
 * is something new in it: a byte to the program for input, a byte (or more)
 * from it when it has drawn. So nothing it prints is seen once it has a window.
 * Neither side trusts what the other can write.
 *
 * Not stable yet: programs outside this tree must expect it to change.
 */
#ifndef AUREON_USER_WINDOW_H
#define AUREON_USER_WINDOW_H

#include "aureon.h"

#define WINDOW_WIDTH  744 /* pixels, of every window */
#define WINDOW_HEIGHT 396
#define WINDOW_INPUTS 64 /* a power of 2 */

struct window_input {
    int key;     /* -1: the mouse */
    int x, y;    /* in the window */
    int buttons; /* held: 1 left, 2 right, 4 middle; 0 too when it leaves */
};

struct window_memory {
    unsigned int opened;     /* by the program: it draws, and does not print */
    unsigned int head, tail; /* inputs so far: put in, by desk; taken, by the program */
    struct window_input inputs[WINDOW_INPUTS];
    unsigned int pixels[WINDOW_HEIGHT][WINDOW_WIDTH]; /* 0x00RRGGBB */
};

/* What was drawn is to be seen. Waits while desk is behind. */
static inline void window_show(void)
{
    write("*", 1);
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
    __atomic_store_n(&w->opened, 1, __ATOMIC_RELEASE);
    window_show();
    return w;
}

/* Wait for a key or the mouse; 0 when the window is closed. */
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
