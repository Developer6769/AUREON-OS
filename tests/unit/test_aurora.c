/*
 * tests/unit/test_aurora.c - Host-side tests of lib/art: the wallpaper is the
 * same at any zoom, and every icon has 16 letters in each of its 16 rows.
 */
#include "lib/art/aurora.h"
#include "lib/art/pixel_art.h"
#include "unit_test.h"

#include <string.h>

#define WIDTH  640
#define HEIGHT 400
#define ZOOM   8

int main(void)
{
    static uint32_t large[WIDTH * HEIGHT], little[WIDTH / ZOOM * (HEIGHT / ZOOM)];
    for (size_t theme = 0; theme < AURORA_THEMES; theme++) {
        aurora_draw(large, WIDTH, HEIGHT, 1, theme);
        aurora_draw(little, WIDTH / ZOOM, HEIGHT / ZOOM, ZOOM, theme);
        int differ = 0;
        for (size_t y = 0; y < HEIGHT / ZOOM; y++) {
            for (size_t x = 0; x < WIDTH / ZOOM; x++) {
                differ += little[y * (WIDTH / ZOOM) + x] != large[y * ZOOM * WIDTH + x * ZOOM];
            }
        }
        CHECK_EQ(differ, 0);
        /* The sky in the corner, and darkness below the hills. */
        CHECK_EQ(large[1] != large[WIDTH * (HEIGHT - 1)], 1);
    }
    const char *const *const arts[] = {
        ART_TERMINAL,   ART_FILES,    ART_EDITOR, ART_SYSTEM, ART_NETWORK, ART_CALENDAR,
        ART_CALCULATOR, ART_STARFALL, ART_WORM,   ART_LIFE,   ART_POWER,   ART_NOTES,
        ART_TASKS,      ART_MONITOR,  ART_THEMES, ART_ABOUT,  ART_RESTART, ART_FILE,
        ART_GEAR,       ART_SHEETS,   ART_WRITER, ART_SLIDES};
    for (size_t i = 0; i < sizeof arts / sizeof arts[0]; i++) {
        for (size_t row = 0; row < PIXEL_ART_SIZE; row++) {
            CHECK_EQ(strlen(arts[i][row]), PIXEL_ART_SIZE);
            for (size_t c = 0; c < PIXEL_ART_SIZE; c++) {
                const char letter = arts[i][row][c];
                CHECK_EQ(letter == '.', pixel_art_color(letter) == PIXEL_ART_CLEAR);
            }
        }
    }
    UNIT_TEST_MAIN_END("aurora");
}
