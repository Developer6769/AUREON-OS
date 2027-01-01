/*
 * user/lib/icons.h - Small pictures for programs and buttons, the pixel art of
 * lib/art and shapes.
 */
#ifndef AUREON_USER_ICONS_H
#define AUREON_USER_ICONS_H

#include "canvas.h"

enum icon {
    ICON_FILES, /* pixel art, 16 by 16 or a multiple of that */
    ICON_TERMINAL,
    ICON_CALCULATOR,
    ICON_TASKS,
    ICON_PAINT,
    ICON_NOTEPAD,
    ICON_SETTINGS,
    ICON_TEXT, /* a file */
    ICON_CALENDAR,
    ICON_MONITOR,
    ICON_ABOUT,
    ICON_STARFALL,
    ICON_WORM,
    ICON_LIFE,
    ICON_RESTART,
    ICON_OFF,
    ICON_SHEETS,
    ICON_WRITER,
    ICON_SLIDES,
    ICON_PROGRAM, /* with a letter in it */
    ICON_POWER,   /* this and the next in one color, `color` */
    ICON_THEME,
    ICON_SEARCH,
    ICON_NETWORK,
};

/* Into the square of `size` pixels at (x, y). `letter` is ICON_PROGRAM's. */
void icon_draw(struct canvas *c, enum icon icon, int x, int y, int size, char letter,
               unsigned int color);

#endif /* AUREON_USER_ICONS_H */
