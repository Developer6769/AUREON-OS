/*
 * kernel/ui/screen.h - The whole screen, for one drawer at a time.
 *
 * The text console has the screen until something takes it: the desktop
 * (kernel/ui/desktop.c), or a program through the system calls screen, draw
 * and event. The console's text goes on into its grid meanwhile, and is
 * back on the screen as soon as it is given back, which a program's end
 * does too, however it ends.
 *
 * A program draws by handing over pixels; the framebuffer is not mapped for
 * it. So nothing of its is left to draw on the screen once it has lost it,
 * and the pixel format stays in here.
 */
#ifndef AUREON_KERNEL_SCREEN_H
#define AUREON_KERNEL_SCREEN_H

#include <stdbool.h>
#include <stdint.h>

/* Take the screen for the running thread, hiding the console. False if
 * there is none, or another thread has it. */
bool screen_take(void);

/* Give it back. Nothing happens if thread `id` does not have it. */
void screen_give(uint32_t id);

/* Take it from whichever thread has it, and wait until nothing more of that
 * one's is drawn. */
void screen_take_away(void);

/* While the running thread draws or reads keys as the one that has the
 * screen: false if it has not, else screen_take_away() waits for
 * screen_end(). */
bool screen_begin(void);
void screen_end(void);

/* Whether the running thread has it. */
bool screen_mine(void);

/* Copy `width` x `height` pixels (0x00RRGGBB) at the running program's
 * address `pixels`, `stride` pixels from one row to the next, to (x, y).
 * False if they are not all its memory; what came before that is drawn.
 * Nothing is drawn once it has lost the screen. The rectangle must lie on
 * the screen. */
bool screen_draw(uint64_t pixels, uint64_t stride, uint32_t x, uint32_t y, uint32_t width,
                 uint32_t height);

/* What the mouse did since the last call, and where the pointer is. */
struct screen_mouse {
    uint32_t x, y;    /* pixels */
    uint32_t buttons; /* held: MOUSE_* */
    uint32_t clicks;  /* presses of the left button */
    int32_t wheel;    /* notches toward the user */
};

/* False if it did nothing. For the thread that has the screen. */
bool screen_mouse_take(struct screen_mouse *mouse);

#endif /* AUREON_KERNEL_SCREEN_H */
