/*
 * lib/art/pixel_art.h - The desktops' icons, each 16 rows of 16 letters that
 * stand for colors, so that they can be read and changed here.
 */
#ifndef AUREON_LIB_ART_PIXEL_ART_H
#define AUREON_LIB_ART_PIXEL_ART_H

#include <stdint.h>

#define PIXEL_ART_SIZE  16
#define PIXEL_ART_CLEAR 0xffffffffu

extern const char *const ART_TERMINAL[PIXEL_ART_SIZE];
extern const char *const ART_FILES[PIXEL_ART_SIZE];
extern const char *const ART_EDITOR[PIXEL_ART_SIZE];
extern const char *const ART_SYSTEM[PIXEL_ART_SIZE];
extern const char *const ART_NETWORK[PIXEL_ART_SIZE];
extern const char *const ART_CALENDAR[PIXEL_ART_SIZE];
extern const char *const ART_CALCULATOR[PIXEL_ART_SIZE];
extern const char *const ART_STARFALL[PIXEL_ART_SIZE];
extern const char *const ART_WORM[PIXEL_ART_SIZE];
extern const char *const ART_LIFE[PIXEL_ART_SIZE];
extern const char *const ART_POWER[PIXEL_ART_SIZE];
extern const char *const ART_NOTES[PIXEL_ART_SIZE];
extern const char *const ART_TASKS[PIXEL_ART_SIZE];
extern const char *const ART_MONITOR[PIXEL_ART_SIZE];
extern const char *const ART_THEMES[PIXEL_ART_SIZE];
extern const char *const ART_ABOUT[PIXEL_ART_SIZE];
extern const char *const ART_RESTART[PIXEL_ART_SIZE];
extern const char *const ART_FILE[PIXEL_ART_SIZE];
extern const char *const ART_GEAR[PIXEL_ART_SIZE];
extern const char *const ART_SHEETS[PIXEL_ART_SIZE];
extern const char *const ART_WRITER[PIXEL_ART_SIZE];
extern const char *const ART_SLIDES[PIXEL_ART_SIZE];

/* A letter's color, 0xRRGGBB; PIXEL_ART_CLEAR: what is behind shows. */
uint32_t pixel_art_color(char letter);

#endif /* AUREON_LIB_ART_PIXEL_ART_H */
