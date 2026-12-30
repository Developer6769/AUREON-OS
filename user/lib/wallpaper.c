/*
 * user/lib/wallpaper.c - The desktop's background. See wallpaper.h.
 *
 * Sheets lie on each other, each with a wavy upper edge that catches the light;
 * further down it is darker. A pixel shows the front one that reaches it.
 */
#include "wallpaper.h"

#include "canvas.h"

#define SHEETS 7
#define TURN   16384 /* a whole turn */

/* About 4096 times the sine, from two parabolas. */
static int sine(int angle)
{
    const int a = angle & (TURN - 1), half = a % (TURN / 2);
    const int value = half * (TURN / 2 - half) / 4096;
    return a < TURN / 2 ? value : -value;
}

/* A sheet's edge, in 1/256 of the height: where it is at the left, how much
 * higher at the right, and its wave. */
static const struct sheet {
    int left, rise, wave, start, length; /* `length`: turns across, in 1/1024 */
    unsigned int light[2], deep[2];      /* on a light and on a dark desktop */
} sheets[SHEETS] = {
    {150, 120, 34, 100, 700, {0xc9e2fb, 0x1c4f96}, {0x9cc6f3, 0x0a1f4a}},
    {190, 170, 40, 380, 760, {0xb4d6fa, 0x2a6cc4}, {0x6ea8ea, 0x0b2459}},
    {214, 150, 46, 620, 820, {0x9ccbfa, 0x3a86e0}, {0x4a8de0, 0x0c2a69}},
    {236, 128, 42, 820, 900, {0x86c0fb, 0x4b9df0}, {0x3476d2, 0x0d2e74}},
    {262, 122, 44, 960, 960, {0x78b8fa, 0x55b0f7}, {0x2a68c6, 0x0c2b6c}},
    {292, 116, 40, 1100, 1010, {0x6cb0f8, 0x4a9bea}, {0x2560ba, 0x0a235a}},
    {326, 104, 36, 1260, 1060, {0x62a8f4, 0x3b82d2}, {0x1f56ac, 0x081b46}},
};

/* The same picture in another color: its red, green and blue change places. */
static unsigned int tinted(unsigned int color, int which)
{
    const unsigned int red = color >> 16 & 255, green = color >> 8 & 255, blue = color & 255;
    return which == 1   ? red << 16 | blue << 8 | green
           : which == 2 ? green << 16 | red << 8 | blue
           : which == 3 ? blue << 16 | green << 8 | red
                        : color;
}

void wallpaper_draw(unsigned int *pixels, int width, int height, int which, int dark)
{
    const int shade = dark != 0;
    const unsigned int sky_top = dark ? 0x070d1c : 0xdcebfb;
    const unsigned int sky_low = dark ? 0x10254f : 0xbcd9f7;
    for (int x = 0; x < width; x++) {
        int edges[SHEETS]; /* in 1/16 pixel */
        const int across = (int)((long)x * TURN / width);
        for (int i = 0; i < SHEETS; i++) {
            const struct sheet *s = &sheets[i];
            const int bend = sine((s->start * TURN + across * s->length) / 1024);
            const int second = sine((3 * s->start * TURN + 2 * across * s->length) / 1024);
            const int up = s->rise * across / 4 + s->wave * bend + s->wave * second / 3;
            edges[i] = (int)(((long)s->left * 4096 - up) * height / 65536);
        }
        for (int y = 0; y < height; y++) {
            unsigned int color = canvas_mix(sky_top, sky_low, y * 255 / height);
            for (int i = 0; i < SHEETS; i++) {
                const int depth = y * 16 - edges[i];
                if (depth <= -16) {
                    continue;
                }
                /* The light goes quickly at the edge and slowly after it. */
                const long far = (long)(depth > 0 ? depth : 0) * 1024 / (height * 16);
                const int fade = (int)(255 - 255 * 90 / (90 + far));
                const unsigned int sheet =
                    canvas_mix(sheets[i].light[shade], sheets[i].deep[shade], fade);
                color = depth >= 0 ? sheet : canvas_mix(color, sheet, (depth + 16) * 255 / 16);
            }
            pixels[(long)y * width + x] = tinted(color, which);
        }
    }
}
