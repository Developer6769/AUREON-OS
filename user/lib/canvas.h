/*
 * user/lib/canvas.h - Drawing in memory: rectangles, round corners, shadows and
 * text with smooth edges. Colors are 0x00RRGGBB; `alpha` is 0 to 255.
 *
 * Nothing is drawn outside the canvas's clip rectangle, wherever it is asked
 * for. No system calls: also compiled on the host.
 */
#ifndef AUREON_USER_CANVAS_H
#define AUREON_USER_CANVAS_H

#include "lib/font/font.h"

struct rectangle {
    int x, y, w, h;
};

struct canvas {
    unsigned int *pixels;
    int width, height;     /* rows are `width` apart */
    struct rectangle clip; /* inside it */
};

struct text_style {
    const struct font *font;
    int size; /* in 1/64 pixel */
};

/* Where both are; 0 wide if nowhere. */
struct rectangle canvas_common(struct rectangle a, struct rectangle b);

unsigned int canvas_mix(unsigned int below, unsigned int above, int alpha);

void canvas_fill(struct canvas *c, int x, int y, int w, int h, unsigned int color);

/* A rectangle with round corners. */
void canvas_round(struct canvas *c, struct rectangle r, int radius, unsigned int color, int alpha);

/* The shadow of such a rectangle, around and under it: `alpha` up to its edge,
 * gone `reach` pixels (at most CANVAS_REACH) away. */
#define CANVAS_REACH 32
void canvas_shadow(struct canvas *c, struct rectangle r, int reach, int alpha);

/* How much of pixel (x, y) from a corner is inside a circle of `radius` around
 * (radius, radius): 0 to 255. */
int canvas_corner(int radius, int x, int y);

/* Text with its top at `y`, cut off where it would pass `room` pixels. Where it
 * ends is returned. */
int canvas_text(struct canvas *c, struct text_style style, int x, int y, int room, const char *text,
                unsigned int color);

/* The same in the console's letters, each of their pixels `scale` pixels
 * square: a character is 6 of those wide and 9 high. */
#define PIXEL_TEXT_W 6
#define PIXEL_TEXT_H 9
int canvas_pixel_text(struct canvas *c, int scale, int x, int y, int room, const char *text,
                      unsigned int color);

/* One character, with its top at `y`. */
void canvas_char(struct canvas *c, struct text_style style, int x, int y, char character,
                 unsigned int color);

int canvas_text_width(struct text_style style, const char *text);
int canvas_text_height(struct text_style style);

#endif /* AUREON_USER_CANVAS_H */
