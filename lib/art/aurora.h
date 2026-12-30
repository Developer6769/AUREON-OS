/*
 * lib/art/aurora.h - The desktops' wallpaper, a night sky with an aurora over
 * dark hills, and the color themes it comes in.
 */
#ifndef AUREON_LIB_ART_AURORA_H
#define AUREON_LIB_ART_AURORA_H

#include <stddef.h>
#include <stdint.h>

struct aurora_theme {
    const char *name;
    uint32_t sky_top, sky_bottom;
    uint32_t high, high_edge, low; /* the two curtains of light */
    uint32_t hills;
    uint32_t accent, accent_text; /* lines, and headings */
};

#define AURORA_THEMES 5
extern const struct aurora_theme aurora_themes[AURORA_THEMES];

/* Fill `width` by `height` pixels, 0xRRGGBB. `zoom` 1: the picture itself; n:
 * a small one, of every nth pixel of a screen n times as large. */
void aurora_draw(uint32_t *pixels, uint32_t width, uint32_t height, uint32_t zoom, size_t theme);

#endif /* AUREON_LIB_ART_AURORA_H */
