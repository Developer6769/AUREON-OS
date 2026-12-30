/*
 * user/lib/icons.h - Small pictures for programs and buttons, drawn from shapes
 * at any size.
 */
#ifndef AUREON_USER_ICONS_H
#define AUREON_USER_ICONS_H

#include "canvas.h"

enum icon {
    ICON_START,
    ICON_FILES,
    ICON_TERMINAL,
    ICON_CALCULATOR,
    ICON_SYSTEM,
    ICON_PAINT,
    ICON_NOTEPAD,
    ICON_SETTINGS,
    ICON_TEXT,    /* a file */
    ICON_PROGRAM, /* with a letter in it */
    ICON_POWER,   /* this and the next in one color, `color` */
    ICON_THEME,
    ICON_SEARCH,
    ICON_NETWORK,
    ICON_NO_NETWORK,
};

/* Into the square of `size` pixels at (x, y). `letter` is ICON_PROGRAM's. */
void icon_draw(struct canvas *c, enum icon icon, int x, int y, int size, char letter,
               unsigned int color);

#endif /* AUREON_USER_ICONS_H */
