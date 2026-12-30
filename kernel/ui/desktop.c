/*
 * kernel/ui/desktop.c - The graphical desktop. See desktop.h.
 *
 * Everything is drawn into a back buffer in RAM (0x00RRGGBB pixels) and
 * copied to the framebuffer, so nothing flickers. The wallpaper is drawn
 * once into a buffer of its own; each frame starts from a copy of it.
 * A third buffer holds what the screen shows, so that a frame writes to
 * the framebuffer (slow memory) only the part of each row that changed.
 *
 * The windows (one of each kind) are kept in the order they lie on each
 * other; the topmost has the keys, or the icons do. The taskbar in the top
 * bar has a button for each.
 *
 * Text uses the console's 5x7 font at twice its size in 12x18 cells, the
 * same as the console, so the boot test can read the bars.
 */
#include "kernel/ui/desktop.h"

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/smp.h"
#include "drivers/input/mouse.h"
#include "drivers/timer/pit.h"
#include "drivers/video/fb_console.h"
#include "drivers/video/font.h"
#include "drivers/video/framebuffer.h"
#include "kernel/fs/vfs.h"
#include "kernel/net/net.h"
#include "kernel/net/tcp.h"
#include "kernel/power/battery.h"
#include "kernel/process/users.h"
#include "kernel/sched/sched.h"
#include "kernel/sched/waitq.h"
#include "kernel/ui/console.h"
#include "kernel/ui/screen.h"
#include "lib/format.h"
#include "lib/net/dns.h"
#include "lib/net/http.h"
#include "lib/net/weather.h"
#include "lib/string.h"
#include "lib/text/expr.h"
#include "lib/text/key_codes.h"
#include "lib/time/calendar.h"
#include "mm/kheap.h"
#include "mm/pmm.h"

#include <stdint.h>

#define BAR_HEIGHT  34 /* the top bar and the bottom (status) bar */
#define CELL_W      12 /* text cells, as on the console */
#define CELL_H      18
#define ICON_SCALE  3 /* 16x16 icon art drawn 48x48 */
#define ICON_SIZE   (16 * ICON_SCALE)
#define SLOT_W      120 /* an icon with its label */
#define SLOT_H      104
#define ROW_H       22 /* a line in a window */
#define ESC         0x1b
#define BACKSPACE   0x08
#define DELETE_KEY  0x7f
#define TEXT_MAX    4096
#define TITLE_H     34 /* a window's title bar */
#define FILES_MAX   192
#define NAME_MAX    256 /* all of any name: a cut one would be another file */
#define PATH_MAX    256
#define TRANSPARENT 0xffffffffu

/* clang-format off */
static const char *const ICON_TERMINAL[16] = {
    "................",
    ".dddddddddddddd.",
    ".dkkkkkkkkkkkkd.",
    ".dkGkkkkkkkkkkd.",
    ".dkkGkkkkkkkkkd.",
    ".dkkkGkkkkkkkkd.",
    ".dkkGkkkkkkkkkd.",
    ".dkGkkkGGGGkkkd.",
    ".dkkkkkkkkkkkkd.",
    ".dkkkkkkkkkkkkd.",
    ".dddddddddddddd.",
    "......dggd......",
    ".....ddggdd.....",
    "...gggggggggg...",
    "...dddddddddd...",
    "................",
};
static const char *const ICON_FILES[16] = {
    "................",
    "................",
    "..nnnnn.........",
    ".nooooon........",
    ".noooooonnnnnnn.",
    ".nooooooooooooon",
    ".nyyyyyyyyyyyyyn",
    ".nyyyyyyyyyyyyyn",
    ".nyyyyyyyyyyyyyn",
    ".nyyyyyyyyyyyyyn",
    ".nyyyyyyyyyyyyyn",
    ".nyyyyyyyyyyyyyn",
    ".nyyyyyyyyyyyyyn",
    ".nnnnnnnnnnnnnnn",
    "................",
    "................",
};
static const char *const ICON_EDITOR[16] = {
    "................",
    "...ddddddddd....",
    "...dwwwwwwwdd...",
    "...dwwwwwwwwdd..",
    "...dwbbbbbwwwd..",
    "...dwwwwwwwwwd..",
    "...dwbbbbbbbwd..",
    "...dwwwwwwwwwd..",
    "...dwbbbbbbwwd..",
    "...dwwwwwwwwwd..",
    "...dwbbbbbbbwd..",
    "...dwwwwwwwwwd..",
    "...dwbbbbwwwwd..",
    "...dwwwwwwwwwd..",
    "...ddddddddddd..",
    "................",
};
static const char *const ICON_SYSTEM[16] = {
    "................",
    "................",
    "...y.y.y.y.y....",
    "..ddddddddddd...",
    ".ydkkkkkkkkkdy..",
    "..dkccccccckd...",
    ".ydkcwwwwwckdy..",
    "..dkcwwwwwckd...",
    ".ydkcwwwwwckdy..",
    "..dkcwwwwwckd...",
    ".ydkccccccckdy..",
    "..dkkkkkkkkkd...",
    "..ddddddddddd...",
    "...y.y.y.y.y....",
    "................",
    "................",
};
static const char *const ICON_NETWORK[16] = {
    "................",
    ".....dddddd.....",
    "...ddBbBBbBdd...",
    "..dbBbbBBbbBbd..",
    "..dBBBBBBBBBBd..",
    ".dbbBbbBBbbBbbd.",
    ".dbBbbbBBbbbBbd.",
    ".dBBBBBBBBBBBBd.",
    ".dBBBBBBBBBBBBd.",
    ".dbBbbbBBbbbBbd.",
    ".dbbBbbBBbbBbbd.",
    "..dBBBBBBBBBBd..",
    "..dbBbbBBbbBbd..",
    "...ddBbBBbBdd...",
    ".....dddddd.....",
    "................",
};
static const char *const ICON_CALENDAR[16] = {
    "................",
    "...d......d.....",
    ".rrdrrrrrrdrrrr.",
    ".rrrrrrrrrrrrrr.",
    ".rrrrrrrrrrrrrr.",
    ".wwwwwwwwwwwwww.",
    ".wkwkwkwkwkwkww.",
    ".wwwwwwwwwwwwww.",
    ".wkwkwkwkwkwkww.",
    ".wwwwwwwwwwwwww.",
    ".wkwkwkwrrwkwww.",
    ".wwwwwwwrrwwwww.",
    ".wkwkwkwkwkwwww.",
    ".wwwwwwwwwwwwww.",
    ".gggggggggggggg.",
    "................",
};
static const char *const ICON_CALCULATOR[16] = {
    "................",
    "..dddddddddddd..",
    "..dggggggggggd..",
    "..dgggggggkggd..",
    "..dggggggggggd..",
    "..dddddddddddd..",
    "..dwwdwwdwwrrd..",
    "..dwwdwwdwwrrd..",
    "..dddddddddddd..",
    "..dwwdwwdwwrrd..",
    "..dwwdwwdwwrrd..",
    "..dddddddddddd..",
    "..dwwdwwdwwrrd..",
    "..dwwdwwdwwrrd..",
    "..dddddddddddd..",
    "................",
};
static const char *const ICON_STARFALL[16] = {
    "................",
    ".......oo....w..",
    "......oyyo......",
    "......oyyo......",
    ".....oyyyyo.....",
    "ooooooyyyyoooooo",
    "oyyyyyyyyyyyyyyo",
    ".oyyyyyyyyyyyyo.",
    "..oyyyyyyyyyyo..",
    "...oyyyyyyyyo...",
    "...oyyyyyyyyo...",
    "..oyyyyooyyyyo..",
    "..oyyyo..oyyyo..",
    ".oyyo......oyyo.",
    ".ooo........ooo.",
    "................",
};
static const char *const ICON_WORM[16] = {
    "................",
    "................",
    "..........GGG...",
    ".........GlllG..",
    "........GlllkkG.",
    "........GllllllG",
    "........GllGGGG.",
    "..GGGG..GllG....",
    ".GllllG.GllG....",
    "GllGGllGGllG....",
    "GllG.GlllllG....",
    "GllG..GlllG.....",
    ".GlG...GGG......",
    "..GlG...........",
    "...GG...........",
    "................",
};
static const char *const ICON_LIFE[16] = {
    "................",
    ".ddd.ddd.lll.ddd",
    ".ddd.ddd.lll.ddd",
    ".ddd.ddd.lll.ddd",
    "................",
    ".lll.ddd.lll.ddd",
    ".lll.ddd.lll.ddd",
    ".lll.ddd.lll.ddd",
    "................",
    ".ddd.lll.lll.ddd",
    ".ddd.lll.lll.ddd",
    ".ddd.lll.lll.ddd",
    "................",
    ".ddd.ddd.ddd.lll",
    ".ddd.ddd.ddd.lll",
    ".ddd.ddd.ddd.lll",
};
static const char *const ICON_POWER[16] = {
    "................",
    ".......rr.......",
    ".......rr.......",
    "...rr..rr..rr...",
    "..rrr..rr..rrr..",
    "..rrr..rr..rrr..",
    ".rrr...rr...rrr.",
    ".rrr...rr...rrr.",
    ".rr....rr....rr.",
    ".rrr........rrr.",
    ".rrr........rrr.",
    "..rrr......rrr..",
    "..rrrr....rrrr..",
    "...rrrrrrrrrr...",
    ".....rrrrrr.....",
    "................",
};
static const char *const ICON_NOTES[16] = {
    "................",
    "..yyyyyyyyyyy...",
    "..yyyyyyyyyyy...",
    "..yynnnnnnnyy...",
    "..yyyyyyyyyyy...",
    "..yynnnnnnnyy...",
    "..yyyyyyyyyyy...",
    "..yynnnnnyyyy...",
    "..yyyyyyyyyyy...",
    "..yynnnnnnnyy...",
    "..yyyyyyyyyyy...",
    "..yyyyyyyyyoo...",
    "..yyyyyyyyoo....",
    "..yyyyyyyoo.....",
    "................",
    "................",
};
static const char *const ICON_TASKS[16] = {
    "................",
    ".dddddddddddddd.",
    ".dkkkkkkkkkkkkd.",
    ".dkkkkkkkkkklkd.",
    ".dkkkkkkklkklkd.",
    ".dkkkklkklkklkd.",
    ".dkkkklkkGkkGkd.",
    ".dklkkGkkGkkGkd.",
    ".dkGkkGkkGkkGkd.",
    ".dkkkkkkkkkkkkd.",
    ".dddddddddddddd.",
    "......dggd......",
    ".....ddggdd.....",
    "...gggggggggg...",
    "...dddddddddd...",
    "................",
};
static const char *const ICON_MONITOR[16] = {
    "................",
    ".dddddddddddddd.",
    ".dkkkkkkkkkkkkd.",
    ".dkkkkckkkkkkkd.",
    ".dkkkkckkkkkkkd.",
    ".dkkkcckkkkkkkd.",
    ".dkkkckckkkkkkd.",
    ".dccckckcckcccd.",
    ".dkkkkkckkckkkd.",
    ".dkkkkkckkkkkkd.",
    ".dkkkkkkkkkkkkd.",
    ".dddddddddddddd.",
    "......dggd......",
    "...gggggggggg...",
    "...dddddddddd...",
    "................",
};
static const char *const ICON_THEMES[16] = {
    "................",
    ".....nnnnnn.....",
    "...nnyyyyyynn...",
    "..nyyrryyyyyyn..",
    ".nyyyrryyybbyyn.",
    ".nyyyyyyyybbyyn.",
    "nyyGGyyyyyyyyyyn",
    "nyyGGyyyyyyyyyyn",
    "nyyyyyyyyyyyyyn.",
    "nyyyyyyyyynnnn..",
    ".nyyccyyyn......",
    ".nyyccyyyn......",
    "..nyyyyyyyn.....",
    "...nnyyyyyn.....",
    ".....nnnnn......",
    "................",
};
static const char *const ICON_ABOUT[16] = {
    "................",
    ".....bbbbbb.....",
    "...bbbbbbbbbb...",
    "..bbbbbwwbbbbb..",
    "..bbbbbwwbbbbb..",
    ".bbbbbbbbbbbbbb.",
    ".bbbbbwwwbbbbbb.",
    ".bbbbbbwwbbbbbb.",
    ".bbbbbbwwbbbbbb.",
    ".bbbbbbwwbbbbbb.",
    "..bbbbbwwbbbbb..",
    "..bbbbwwwwbbbb..",
    "...bbbbbbbbbb...",
    ".....bbbbbb.....",
    "................",
    "................",
};
static const char *const ICON_RESTART[16] = {
    "................",
    ".....cccccc.....",
    "...cccccccccc...",
    "..ccc......ccc..",
    ".ccc.....ccccccc",
    ".cc.......ccccc.",
    ".cc........ccc..",
    ".cc.........c...",
    ".cc.............",
    ".cc..........cc.",
    ".ccc........ccc.",
    "..ccc......ccc..",
    "...cccccccccc...",
    ".....cccccc.....",
    "................",
    "................",
};
static const char *const ICON_FILE[16] = {
    "................",
    "...ddddddd......",
    "...dwwwwwdd.....",
    "...dwwwwwdwd....",
    "...dwwwwwddddd..",
    "...dwggggwwwwd..",
    "...dwwwwwwwwwd..",
    "...dwgggggggwd..",
    "...dwwwwwwwwwd..",
    "...dwggggggwwd..",
    "...dwwwwwwwwwd..",
    "...dwgggggggwd..",
    "...dwwwwwwwwwd..",
    "...dwwwwwwwwwd..",
    "...ddddddddddd..",
    "................",
};
/* clang-format on */

/* The colors of the icon art's letters. */
static uint32_t art_color(char c)
{
    switch (c) {
    case 'k':
        return 0x10131c;
    case 'd':
        return 0x3c4258;
    case 'g':
        return 0x9aa0b4;
    case 'w':
        return 0xf2f4f8;
    case 'b':
        return 0x2f6fd8;
    case 'B':
        return 0x8cc4ff;
    case 'c':
        return 0x4fd2e8;
    case 'y':
        return 0xfacc3c;
    case 'o':
        return 0xe8902a;
    case 'n':
        return 0xb87418;
    case 'r':
        return 0xe84a4a;
    case 'G':
        return 0x2f9e52;
    case 'l':
        return 0x8af07a;
    default:
        return TRANSPARENT;
    }
}

/* What an icon opens. LEAVE to RUN are the windows; LEAVE is none of them. */
enum action { LEAVE, FILES, SYSTEM, NETWORK, MONITOR, TASKS, CALENDAR, THEMES, CALCULATOR, RUN };

struct icon {
    const char *label;
    const char *const *art;
    const char *about; /* for the status bar */
    enum action action;
    const char *command; /* RUN: the command line */
    bool wait;           /* RUN: wait for a key afterwards */
};

static const struct icon icons[] = {
    {"Terminal", ICON_TERMINAL, "Terminal - back to the AUREON shell", LEAVE, NULL, false},
    {"Files", ICON_FILES, "Files - browse folders and files", FILES, NULL, false},
    {"Editor", ICON_EDITOR, "Editor - write notes in /home/notes.txt", RUN, "edit /home/notes.txt",
     false},
    {"System", ICON_SYSTEM, "System - processor, memory, battery, disk", SYSTEM, NULL, false},
    {"Network", ICON_NETWORK, "Network - addresses, traffic, ping", NETWORK, NULL, false},
    {"Calendar", ICON_CALENDAR, "Calendar - month by month", CALENDAR, NULL, false},
    {"Starfall", ICON_STARFALL, "Starfall - catch the stars, dodge the rocks", RUN, "starfall",
     false},
    {"Worm", ICON_WORM, "Worm - steer the worm to the food", RUN, "worm", false},
    {"Life", ICON_LIFE, "Life - Conway's Game of Life", RUN, "life", false},
    {"Notes", ICON_NOTES, "Notes - the notes in /home/notes.txt", RUN, "note", true},
    {"Tasks", ICON_TASKS, "Tasks - what runs, its CPU use, and ending it", TASKS, NULL, false},
    {"Monitor", ICON_MONITOR, "Monitor - processor, memory and network, live", MONITOR, NULL,
     false},
    {"Themes", ICON_THEMES, "Themes - the wallpaper and its colors", THEMES, NULL, false},
    {"Calculator", ICON_CALCULATOR, "Calculator - whole numbers, 64 bits", CALCULATOR, NULL, false},
    {"About", ICON_ABOUT, "About - this system at a glance", RUN, "neofetch", true},
    {"Restart", ICON_RESTART, "Restart - restart the computer", RUN, "reboot", false},
    {"Shut down", ICON_POWER, "Shut down - turn the computer off", RUN, "shutdown", false},
};
#define ICON_COUNT (sizeof icons / sizeof icons[0])

/* ---- Themes ------------------------------------------------------------- */

struct theme {
    const char *name;
    uint32_t sky_top, sky_bottom;
    uint32_t high, high_edge, low; /* the two curtains of light */
    uint32_t hills;
    uint32_t accent, accent_text; /* lines, and headings */
};
static const struct theme themes[] = {
    {"Aurora", 0x080b20, 0x2a1748, 0x34e6a0, 0x9cffd0, 0xb45cff, 0x0b0e1e, 0x34e6a0, 0x7ff0c0},
    {"Sunset", 0x1b1038, 0xc4553f, 0xff9a4a, 0xffe0a0, 0xff4f7a, 0x1a0c1e, 0xff9a4a, 0xffc890},
    {"Ocean", 0x04121f, 0x0a4a66, 0x2fc4e8, 0xb0f4ff, 0x2f6fd8, 0x03101a, 0x2fc4e8, 0x8ce8ff},
    {"Rose", 0x160a1c, 0x4a1a3c, 0xff6fb0, 0xffd0e6, 0x8a6cff, 0x12081a, 0xff6fb0, 0xffb0d4},
    {"Graphite", 0x101216, 0x2a2e36, 0x7a8494, 0xd0d6e0, 0x505a6c, 0x0a0c10, 0x9aa8c0, 0xc8d2e4},
};
#define THEME_COUNT (sizeof themes / sizeof themes[0])
static size_t theme_chosen;
#define THEME (&themes[theme_chosen])

/* ---- Pixels ------------------------------------------------------------- */

static uint32_t *back;      /* what is drawn, before it is shown */
static uint32_t *wallpaper; /* the wallpaper alone */
static uint32_t *shown_now; /* what the screen shows, but the pointer; NULL: not kept */
static bool shown_valid;    /* shown_now matches the screen */
static uint32_t width, height;

static void fill(int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color)
{
    const int32_t x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y;
    const int32_t x1 = x + w > (int32_t)width ? (int32_t)width : x + w;
    const int32_t y1 = y + h > (int32_t)height ? (int32_t)height : y + h;
    for (int32_t py = y0; py < y1; py++) {
        uint32_t *row = back + (size_t)py * width;
        for (int32_t px = x0; px < x1; px++) {
            row[px] = color;
        }
    }
}

static uint32_t mix(uint32_t under, uint32_t over, uint32_t alpha)
{
    const uint32_t inverse = 255 - alpha;
    const uint32_t r = (((under >> 16) & 0xff) * inverse + ((over >> 16) & 0xff) * alpha) / 255;
    const uint32_t g = (((under >> 8) & 0xff) * inverse + ((over >> 8) & 0xff) * alpha) / 255;
    const uint32_t b = ((under & 0xff) * inverse + (over & 0xff) * alpha) / 255;
    return r << 16 | g << 8 | b;
}

static void blend(int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color, uint32_t alpha)
{
    const int32_t x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y;
    const int32_t x1 = x + w > (int32_t)width ? (int32_t)width : x + w;
    const int32_t y1 = y + h > (int32_t)height ? (int32_t)height : y + h;
    for (int32_t py = y0; py < y1; py++) {
        uint32_t *row = back + (size_t)py * width;
        for (int32_t px = x0; px < x1; px++) {
            row[px] = mix(row[px], color, alpha);
        }
    }
}

/* How much of a pixel lies inside a corner's quarter circle, 0..16; `cx` and
 * `cy` count from 1, the pixel next to the circle's center. */
static uint32_t corner_cover(int32_t cx, int32_t cy, int32_t radius)
{
    uint32_t inside = 0;
    for (int32_t i = 0; i < 16; i++) { /* 4x4 points, in eighths of a pixel */
        const int32_t x = 8 * cx - 7 + 2 * (i % 4), y = 8 * cy - 7 + 2 * (i / 4);
        inside += x * x + y * y <= 64 * radius * radius;
    }
    return inside;
}

/* A rectangle with rounded, smoothed corners of `radius`, blended in at
 * `alpha` (255: solid). */
static void round_rect(int32_t x, int32_t y, int32_t w, int32_t h, int32_t radius, uint32_t color,
                       uint32_t alpha)
{
    for (int32_t py = 0; py < h; py++) {
        const int32_t sy = y + py;
        if (sy < 0 || sy >= (int32_t)height) {
            continue;
        }
        const int32_t cy =
            py < radius ? radius - py : (py >= h - radius ? py - (h - radius - 1) : 0);
        for (int32_t px = 0; px < w; px++) {
            const int32_t sx = x + px;
            if (sx < 0 || sx >= (int32_t)width) {
                continue;
            }
            const int32_t cx =
                px < radius ? radius - px : (px >= w - radius ? px - (w - radius - 1) : 0);
            const uint32_t a = cx > 0 && cy > 0 ? alpha * corner_cover(cx, cy, radius) / 16 : alpha;
            uint32_t *p = back + (size_t)sy * width + sx;
            *p = a >= 255 ? color : mix(*p, color, a);
        }
    }
}

/* A glyph with each of its pixels `scale` pixels square. */
static void draw_char_scaled(int32_t x, int32_t y, char c, uint32_t color, int32_t scale)
{
    for (unsigned int row = 0; row < FONT_GLYPH_HEIGHT; row++) {
        const uint8_t bits = font_glyph_row(c, row);
        for (unsigned int column = 0; column < FONT_GLYPH_WIDTH; column++) {
            if (bits & (1u << (FONT_GLYPH_WIDTH - 1 - column))) {
                fill(x + (int32_t)column * scale, y + ((int32_t)row + 1) * scale, scale, scale,
                     color);
            }
        }
    }
}

static void draw_char(int32_t x, int32_t y, char c, uint32_t color)
{
    draw_char_scaled(x, y, c, color, 2);
}

/* Text from (x, y), at most `cells` characters; returns its width. */
static int32_t draw_text(int32_t x, int32_t y, const char *text, uint32_t color, size_t cells)
{
    size_t i = 0;
    for (; text[i] != '\0' && text[i] != '\n' && i < cells; i++) {
        draw_char(x + (int32_t)i * CELL_W, y, text[i], color);
    }
    return (int32_t)i * CELL_W;
}

static int32_t text_width(const char *text)
{
    return (int32_t)strlen(text) * CELL_W;
}

static void draw_art(int32_t x, int32_t y, const char *const art[16], int32_t scale)
{
    for (int32_t row = 0; row < 16; row++) {
        for (int32_t column = 0; column < 16; column++) {
            const uint32_t color = art_color(art[row][column]);
            if (color != TRANSPARENT) {
                fill(x + column * scale, y + row * scale, scale, scale, color);
            }
        }
    }
}

/* ---- The wallpaper: a night sky with an aurora over dark hills ----------- */

static const int8_t SINE[64] = {
    0,    12,   25,   37,   49,   60,   71,   81,  90,  98,  106,  112,  117,  122,  125,  126,
    127,  126,  125,  122,  117,  112,  106,  98,  90,  81,  71,   60,   49,   37,   25,   12,
    0,    -12,  -25,  -37,  -49,  -60,  -71,  -81, -90, -98, -106, -112, -117, -122, -125, -126,
    -127, -126, -125, -122, -117, -112, -106, -98, -90, -81, -71,  -60,  -49,  -37,  -25,  -12,
};

/* The sine of `x` along waves `length` pixels long, times `size` pixels;
 * `shift` is in 64ths of a wave. Between the table's points, a line. */
static int32_t wave(uint32_t x, uint32_t length, uint32_t shift, int32_t size)
{
    const uint32_t phase = x * 64 * 256 / length + shift * 256; /* a full turn is 64 * 256 */
    const int32_t a = SINE[(phase >> 8) & 63], b = SINE[((phase >> 8) + 1) & 63];
    return (a * 256 + (b - a) * (int32_t)(phase & 255)) * size / (127 * 256);
}

static uint32_t lerp(uint32_t a, uint32_t b, uint32_t t, uint32_t range)
{
    return mix(a, b, t * 255 / (range == 0 ? 1 : range));
}

static void draw_wallpaper(void)
{
    const struct theme *t = THEME;
    const int32_t h = (int32_t)height;
    const int32_t tall = h / 5; /* how far the light reaches up */
    for (uint32_t x = 0; x < width; x++) {
        /* Two curtains of light in soft vertical rays, and the hills. */
        const int32_t high = h * 30 / 100 + wave(x, 760, 0, h / 16) + wave(x, 230, 9, h / 50);
        const int32_t low = h * 44 / 100 + wave(x, 520, 20, h / 22);
        const int32_t hills = h * 84 / 100 + wave(x, 610, 5, h / 28) + wave(x, 170, 30, h / 90);
        const int32_t rays = 128 + wave(x, 61, 3, 20) + wave(x, 23, 11, 12); /* 96..160 */
        for (int32_t y = 0; y < h; y++) {
            uint32_t c = lerp(t->sky_top, t->sky_bottom, (uint32_t)y, (uint32_t)h);
            /* Stars, scattered by a hash of the position. */
            const uint32_t hash = (x * 73856093u) ^ ((uint32_t)y * 19349663u);
            if (y < hills && hash % 997u == 0) {
                c = mix(c, 0xffffff, 120 + hash % 135u);
            }
            if (y <= high && y > high - tall) {
                c = mix(c, y > high - 6 ? t->high_edge : t->high,
                        (uint32_t)(150 * (tall - (high - y)) / tall * rays / 160));
            } else if (y > high && y < high + 14) {
                c = mix(c, t->high, (uint32_t)(150 * (14 - (y - high)) / 14 * rays / 160));
            }
            if (y <= low && y > low - tall / 2) {
                c = mix(c, t->low,
                        (uint32_t)(90 * (tall / 2 - (low - y)) / (tall / 2) * rays / 160));
            } else if (y > low && y < low + 40) {
                c = mix(c, t->low, (uint32_t)(90 * (40 - (y - low)) / 40 * rays / 160));
            }
            if (y >= hills) {
                c = lerp(t->hills, mix(t->hills, 0, 140), (uint32_t)(y - hills),
                         (uint32_t)(h - hills + 1));
            }
            wallpaper[(size_t)y * width + x] = c;
        }
    }
}

/* ---- Showing the back buffer, and the pointer over it ------------------ */

/* The mouse pointer, drawn straight onto the screen over the back buffer's
 * copy, so moving it costs only its own pixels. */
static const char *const POINTER[] = {
    "k...........", "kk..........", "kwk.........", "kwwk........", "kwwwk.......",
    "kwwwwk......", "kwwwwwk.....", "kwwwwwwk....", "kwwwwwwwk...", "kwwwwwwwwk..",
    "kwwwwwwwwwk.", "kwwwwwwkkkkk", "kwwwkwwk....", "kwwk.kwwk...", "kwk..kwwk...",
    "kk....kwwk..", "k.....kwwk..", ".......kwwk.", "........kk..",
};
#define POINTER_W 12
#define POINTER_H 19

static bool have_mouse;
static uint32_t seen_x, seen_y; /* the vmmouse's last position */
static int32_t pointer_x, pointer_y;

static uint32_t screen_color(uint32_t c)
{
    return framebuffer_color((uint8_t)(c >> 16), (uint8_t)(c >> 8), (uint8_t)c);
}

/* Copy a rectangle of the back buffer to the screen: in each row, from
 * its first pixel that differs from what is shown to its last, or all of
 * it if `all` (where the pointer was drawn over what is kept). */
static void present_rect(int32_t x, int32_t y, int32_t w, int32_t h, bool all)
{
    const struct framebuffer_info *fb = framebuffer_get();
    const bool native = screen_color(0x123456) == 0x123456u;
    const bool compare = !all && shown_now != NULL && shown_valid;
    const int32_t x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y;
    const int32_t x1 = x + w > (int32_t)width ? (int32_t)width : x + w;
    const int32_t y1 = y + h > (int32_t)height ? (int32_t)height : y + h;
    for (int32_t py = y0; py < y1; py++) {
        volatile uint32_t *to =
            (volatile uint32_t *)(fb->virtual_address + (uint64_t)py * fb->pitch);
        const uint32_t *from = back + (size_t)py * width;
        uint32_t *seen = shown_now != NULL ? shown_now + (size_t)py * width : NULL;
        int32_t first = x0, end = x1;
        if (compare) {
            while (first < end && from[first] == seen[first]) {
                first++;
            }
            while (end > first && from[end - 1] == seen[end - 1]) {
                end--;
            }
        }
        for (int32_t px = first; px < end; px++) {
            to[px] = native ? from[px] : screen_color(from[px]);
        }
        if (seen != NULL && end > first) {
            memcpy(seen + first, from + first, (size_t)(end - first) * sizeof *seen);
        }
    }
}

static void draw_pointer(void)
{
    if (!have_mouse) {
        return;
    }
    const struct framebuffer_info *fb = framebuffer_get();
    for (int32_t row = 0; row < POINTER_H; row++) {
        const int32_t y = pointer_y + row;
        if (y >= (int32_t)height) {
            break;
        }
        volatile uint32_t *to =
            (volatile uint32_t *)(fb->virtual_address + (uint64_t)y * fb->pitch);
        for (int32_t column = 0; column < POINTER_W; column++) {
            const int32_t x = pointer_x + column;
            const char c = POINTER[row][column];
            if (x < (int32_t)width && c != '.') {
                to[x] = screen_color(c == 'k' ? 0x10131c : 0xffffff);
            }
        }
    }
}

static void present(void)
{
    present_rect(0, 0, (int32_t)width, (int32_t)height, !shown_valid);
    shown_valid = true;
    draw_pointer();
}

static void move_pointer(int32_t dx, int32_t dy)
{
    present_rect(pointer_x, pointer_y, POINTER_W, POINTER_H, true); /* what was under it */
    pointer_x += dx;
    pointer_y += dy;
    pointer_x = pointer_x < 0 ? 0 : (pointer_x >= (int32_t)width ? (int32_t)width - 1 : pointer_x);
    pointer_y =
        pointer_y < 0 ? 0 : (pointer_y >= (int32_t)height ? (int32_t)height - 1 : pointer_y);
    draw_pointer();
}

/* ---- The desktop's state ----------------------------------------------- */

static const struct desktop_host *host;
static size_t selected;   /* the icon */
static enum action shown; /* the window with the keys; LEAVE: the icons have them */
static char status[128];

struct entry {
    char name[NAME_MAX];
    bool directory;
    uint64_t size;
};
static struct entry entries[FILES_MAX];
static size_t entry_count, entry_selected, entry_top;
static char files_path[PATH_MAX] = "/";

/* The System and Network windows' lines, and the one add_text() adds to. */
struct page {
    char text[TEXT_MAX];
    size_t length;
};
static struct page system_page, network_page, *page = &system_page;

struct window {
    bool open, minimized, maximized;
    int32_t x, y, w, h;
    int32_t old_x, old_y, old_w, old_h; /* before it was maximized */
};
static struct window windows[RUN];
static enum action stack[RUN]; /* the open ones, the topmost last */
static size_t stack_count;

/* What the held mouse button does to the topmost window, and where in the
 * title bar, or from the bottom right corner, it was taken. */
static enum { NO_DRAG, MOVE, RESIZE } dragging;
static int32_t grab_x, grab_y;

/* The thread or file that Y ends or deletes; any other key does not. */
static enum { NOTHING, END_TASK, DELETE_FILE } confirming;

static uint32_t slots_per_column(void)
{
    const uint32_t free_height = height - 2 * BAR_HEIGHT - 40;
    const uint32_t n = free_height / SLOT_H;
    return n == 0 ? 1 : n;
}

static void slot_position(size_t i, int32_t *x, int32_t *y)
{
    const uint32_t per = slots_per_column();
    *x = 28 + (int32_t)(i / per) * SLOT_W;
    *y = BAR_HEIGHT + 24 + (int32_t)(i % per) * SLOT_H;
}

/* Where a window opens: beside the icons, each kind a little further. */
static void place_window(enum action kind)
{
    struct window *win = &windows[kind];
    int32_t w = (int32_t)width - 400 < 760 ? (int32_t)width - 400 : 760;
    if (w < 360) {
        w = (int32_t)width - 40;
    }
    int32_t h = (int32_t)height - 2 * BAR_HEIGHT - 80;
    h = h > 520 ? 520 : h;
    if (kind == CALENDAR || kind == THEMES) {
        w = w > 440 ? 440 : w;
        h = h > 340 ? 340 : h;
    } else if (kind == CALCULATOR) {
        w = w > 340 ? 340 : w;
        h = h > 400 ? 400 : h;
    } else if (kind == MONITOR || kind == TASKS) {
        w = w > 600 ? 600 : w;
        h = h > 460 ? 460 : h;
    }
    const int32_t step = 20 * (int32_t)(kind - FILES);
    int32_t x = (int32_t)width - w - 60 > 300 ? 300 + ((int32_t)width - 300 - w) / 2
                                              : ((int32_t)width - w) / 2;
    int32_t y = BAR_HEIGHT + ((int32_t)height - 2 * BAR_HEIGHT - h) / 2;
    x = x + step + w > (int32_t)width ? x : x + step;
    y = y + step + h > (int32_t)height - BAR_HEIGHT ? y : y + step;
    *win = (struct window){.open = true, .x = x, .y = y, .w = w, .h = h};
}

static bool visible(enum action kind)
{
    return windows[kind].open && !windows[kind].minimized;
}

static size_t visible_rows(enum action kind)
{
    const int32_t rows = (windows[kind].h - TITLE_H - 18) / ROW_H;
    return rows < 1 ? 1 : (size_t)rows;
}

static void set_status(const char *a, const char *b)
{
    size_t n = 0;
    for (const char *p = a; p != NULL && *p != '\0' && n + 1 < sizeof status; p++) {
        status[n++] = *p;
    }
    for (const char *p = b; p != NULL && *p != '\0' && n + 1 < sizeof status; p++) {
        status[n++] = *p;
    }
    status[n] = '\0';
}

/* ---- Drawing ------------------------------------------------------------ */

static struct battery_state battery; /* read now and then, with the clock */

/* clang-format off */
static const char *const BOLT[] = {
    "...yy",
    "..yy.",
    ".yy..",
    "yyyyy",
    "..yy.",
    ".yy..",
    "yy...",
};
static const char *const PLUG[] = {
    ".w..w.",
    ".w..w.",
    "wwwwww",
    "wwwwww",
    ".wwww.",
    "..ww..",
    "..ww..",
    "..ww..",
};
/* clang-format on */

static void draw_pattern(int32_t x, int32_t y, const char *const *rows, size_t count,
                         uint32_t color)
{
    for (size_t r = 0; r < count; r++) {
        for (int32_t c = 0; rows[r][c] != '\0'; c++) {
            if (rows[r][c] != '.') {
                fill(x + c * 2, y + (int32_t)r * 2, 2, 2, color);
            }
        }
    }
}

/* clang-format off */
static const char *const WAVES[] = {
    "......w",
    "......w",
    "....w.w",
    "....w.w",
    "..w.w.w",
    "..w.w.w",
    "w.w.w.w",
};
/* clang-format on */

/* The network: its bars and address (or "offline"), ending at `right`. */
static int32_t draw_network(int32_t right, int32_t text_top)
{
    uint8_t mac[6];
    struct net_config config;
    char label[NET_IP_TEXT_SIZE] = "offline";
    const bool up = net_info(mac, &config) && config.address != 0;
    if (up) {
        net_format_ip(config.address, label);
    }
    const int32_t left = right - text_width(label);
    draw_text(left, text_top, label, up ? 0xe8ecf4 : 0x8088a8, NET_IP_TEXT_SIZE);
    draw_pattern(left - 8 - 14, BAR_HEIGHT / 2 - 8, WAVES, 7, up ? 0x34e6a0 : 0x8088a8);
    return left - 8 - 14;
}

/* The battery, its icon and charge, ending at `right`; returns its left. */
static int32_t draw_battery(int32_t right, int32_t text_top)
{
    const int32_t mid = BAR_HEIGHT / 2 - 1;
    if (!battery.present) { /* mains power: a plug */
        const int32_t left = right - text_width("AC");
        draw_text(left, text_top, "AC", 0xe8ecf4, 4);
        draw_pattern(left - 8 - 12, mid - 8, PLUG, 8, 0xe8ecf4);
        return left - 8 - 12;
    }
    char label[8];
    size_t n = 0;
    if (battery.percent >= 100) {
        label[n++] = '1';
    }
    if (battery.percent >= 10) {
        label[n++] = (char)('0' + battery.percent / 10 % 10);
    }
    label[n++] = (char)('0' + battery.percent % 10);
    label[n++] = '%';
    label[n] = '\0';
    const int32_t text_left = right - text_width(label);
    draw_text(text_left, text_top, label, 0xe8ecf4, 4);
    /* The body: an outline, the cap at the right, the charge inside. */
    const int32_t w = 28, h = 14;
    const int32_t x = text_left - 8 - 3 - w, y = mid - h / 2;
    const uint32_t frame = 0xe8ecf4;
    fill(x, y, w, 2, frame);
    fill(x, y + h - 2, w, 2, frame);
    fill(x, y, 2, h, frame);
    fill(x + w - 2, y, 2, h, frame);
    fill(x + w, y + 4, 3, h - 8, frame);
    const int32_t inner = w - 8;
    const int32_t level = (int32_t)((uint32_t)inner * battery.percent / 100);
    const uint32_t color = battery.charging        ? 0x34e6a0
                           : battery.percent <= 20 ? 0xe84a4a
                                                   : 0x8af07a;
    fill(x + 4, y + 4, level > 0 ? level : 1, h - 8, color);
    if (battery.charging) {
        draw_pattern(x - 6 - 10, mid - 7, BOLT, 7, 0xfacc3c);
        return x - 6 - 10;
    }
    return x;
}

/* The taskbar: the open windows' buttons, in the order of their kinds, each
 * with its icon and the digit that brings it up. */
#define TASK_LEFT 236
#define TASK_W    46
static int32_t taskbar_right; /* where the network's display begins */

static const struct icon *icon_of(enum action kind)
{
    size_t i = 0;
    while (icons[i].action != kind) {
        i++;
    }
    return &icons[i];
}

/* The `n`th open window, from 0, by kind; LEAVE if there are fewer. */
static enum action nth_window(size_t n)
{
    for (enum action kind = FILES; kind < RUN; kind++) {
        if (windows[kind].open && n-- == 0) {
            return kind;
        }
    }
    return LEAVE;
}

static void draw_taskbar(void)
{
    enum action kind;
    for (size_t i = 0; (kind = nth_window(i)) != LEAVE; i++) {
        const int32_t x = TASK_LEFT + (int32_t)i * TASK_W;
        if (x + TASK_W > taskbar_right) {
            break;
        }
        const bool front = kind == shown;
        round_rect(x, 3, TASK_W - 4, BAR_HEIGHT - 8, 5, front ? 0x3a4670 : 0x1e2440,
                   windows[kind].minimized ? 120 : 255);
        draw_char(x + 5, 7, (char)('1' + i), front ? 0xffffff : 0x8088a8);
        draw_art(x + 20, 7, icon_of(kind)->art, 1);
        if (front) {
            fill(x + 6, BAR_HEIGHT - 7, TASK_W - 16, 2, THEME->accent);
        }
    }
}

static void draw_bars(void)
{
    /* Top: the name, and the clock at the right. */
    fill(0, 0, (int32_t)width, BAR_HEIGHT, 0x0d1020);
    fill(0, BAR_HEIGHT - 2, (int32_t)width, 2, THEME->accent);
    const int32_t text_top = (BAR_HEIGHT - CELL_H) / 2;
    const int32_t name = draw_text(12, text_top, "AUREON OS", THEME->accent_text, 20);
    draw_text(12 + name + CELL_W, text_top, "desktop", 0x8088a8, 20);
    char clock[48] = "";
    host->clock(clock, sizeof clock);
    const int32_t clock_left = (int32_t)width - 12 - text_width(clock);
    draw_text(clock_left, text_top, clock, 0xe8ecf4, 40);
    const int32_t battery_left =
        draw_battery(clock_left - (clock[0] != '\0' ? 2 * CELL_W : 0), text_top);
    taskbar_right = draw_network(battery_left - 2 * CELL_W, text_top) - CELL_W;
    draw_taskbar();
    /* Bottom: what is selected, and the keys. */
    fill(0, (int32_t)height - BAR_HEIGHT, (int32_t)width, BAR_HEIGHT, 0x0d1020);
    fill(0, (int32_t)height - BAR_HEIGHT, (int32_t)width, 1, 0x2a3050);
    draw_text(12, (int32_t)height - BAR_HEIGHT + text_top, status, 0xe8ecf4, (width - 24) / CELL_W);
}

static void draw_icons(void)
{
    for (size_t i = 0; i < ICON_COUNT; i++) {
        int32_t x, y;
        slot_position(i, &x, &y);
        if (i == selected && shown == LEAVE) {
            round_rect(x + 2, y - 6, SLOT_W - 4, SLOT_H - 6, 10, 0xffffff, 46);
            round_rect(x + 2, y - 6, SLOT_W - 4, 2, 1, THEME->accent_text, 200);
        }
        draw_art(x + (SLOT_W - ICON_SIZE) / 2, y + 2, icons[i].art, ICON_SCALE);
        const int32_t label_x = x + (SLOT_W - text_width(icons[i].label)) / 2;
        draw_text(label_x + 1, y + ICON_SIZE + 9, icons[i].label, 0x000000, 10);
        draw_text(label_x, y + ICON_SIZE + 8, icons[i].label, 0xf2f4f8, 10);
    }
}

static void select_icon(size_t i);

/* ---- Widgets: the time and the weather, at the top right ---------------- */

#define WIDGET_W     320
#define CLOCK_H      124
#define WEATHER_H    130
#define WIDGET_GAP   16
#define CLOCK_SCALE  6 /* the time's glyphs: 30x42 pixels */
#define WEATHER_KEYS "W or click: update"

static struct weather weather;
static bool weather_known;
static char weather_note[48] = "fetching from wttr.in";
static uint64_t weather_next;     /* pit_ticks() when to fetch again by itself; 0: now */
#define WEATHER_EVERY_MS 1800000u /* 30 minutes; 5 after a failure */
#define WEATHER_RETRY_MS 300000u

/* Where the widgets go; false if the screen is too narrow beside the icons. */
static bool widget_left(int32_t *x)
{
    int32_t icons_right, y;
    slot_position(ICON_COUNT - 1, &icons_right, &y);
    *x = (int32_t)width - WIDGET_W - 24;
    return *x >= icons_right + SLOT_W + 24;
}

static void widget_panel(int32_t x, int32_t y, int32_t h, const char *title)
{
    round_rect(x + 6, y + 8, WIDGET_W, h, 12, 0x000000, 90); /* shadow */
    round_rect(x, y, WIDGET_W, h, 12, 0x161a2a, 200);
    round_rect(x, y, WIDGET_W, 2, 1, THEME->accent_text, 200);
    draw_text(x + 16, y + 10, title, 0x8088a8, 24);
}

/* The date in "2026-12-18 20:30:46" from the host; false if it has none. */
static bool parse_date(const char *clock, int *year, int *month, int *day)
{
    if (strlen(clock) < 19) {
        return false;
    }
    *year =
        (clock[0] - '0') * 1000 + (clock[1] - '0') * 100 + (clock[2] - '0') * 10 + (clock[3] - '0');
    *month = (clock[5] - '0') * 10 + (clock[6] - '0');
    *day = (clock[8] - '0') * 10 + (clock[9] - '0');
    return true;
}

/* The time big, the date under it. */
static void draw_clock_widget(int32_t x, int32_t y, const char *clock)
{
    widget_panel(x, y, CLOCK_H, "Time  -  click: calendar");
    int year, month, day;
    if (!parse_date(clock, &year, &month, &day)) {
        draw_text(x + 16, y + 52, "the clock is not set", 0xe8ecf4, 24);
        return;
    }
    const int32_t advance = (FONT_GLYPH_WIDTH + 1) * CLOCK_SCALE;
    const int32_t time_x = x + (WIDGET_W - 8 * advance + CLOCK_SCALE) / 2;
    for (int32_t i = 0; i < 8; i++) {
        draw_char_scaled(time_x + i * advance, y + 26, clock[11 + i], 0xf2f4f8, CLOCK_SCALE);
    }
    static const char *const days[] = {"Sunday",   "Monday", "Tuesday", "Wednesday",
                                       "Thursday", "Friday", "Saturday"};
    char date[48];
    size_t n = 0;
    const char *parts[] = {days[calendar_weekday(year, month, day)],
                           " ",
                           clock + 8,
                           " ",
                           calendar_month_name(month),
                           " ",
                           clock};
    const size_t lengths[] = {SIZE_MAX, SIZE_MAX, 2, SIZE_MAX, SIZE_MAX, SIZE_MAX, 4};
    for (size_t p = 0; p < sizeof parts / sizeof parts[0]; p++) {
        for (size_t i = 0; parts[p][i] != '\0' && i < lengths[p] && n + 1 < sizeof date; i++) {
            date[n++] = parts[p][i];
        }
    }
    date[n] = '\0';
    draw_text(x + (WIDGET_W - text_width(date)) / 2, y + 90, date, THEME->accent_text, 26);
}

static void draw_weather_widget(int32_t x, int32_t y)
{
    widget_panel(x, y, WEATHER_H, "Weather");
    if (weather_known) {
        size_t town = 0; /* "Sofia, Sofia-Capital, BG": the town is enough */
        while (weather.place[town] != '\0' && weather.place[town] != ',' && town < 24) {
            town++;
        }
        draw_text(x + 16, y + 30, weather.place, 0xe8ecf4, town);
        for (size_t i = 0; weather.temperature[i] != '\0' && i < 6; i++) {
            draw_char_scaled(x + 16 + (int32_t)i * 24, y + 50, weather.temperature[i], 0xf2f4f8, 4);
        }
        draw_text(x + 170, y + 56, weather.conditions, 0xe8ecf4, 12);
        draw_text(x + 170, y + 76, weather.humidity, 0x8088a8, 12);
        draw_text(x + 170 + text_width(weather.humidity) + CELL_W, y + 76, "humid", 0x8088a8, 6);
    }
    draw_text(x + 16, y + WEATHER_H - 28, weather_note, 0x8088a8, 24);
}

static void draw_widgets(const char *clock)
{
    int32_t x;
    if (!widget_left(&x)) {
        return;
    }
    draw_clock_widget(x, BAR_HEIGHT + 24, clock);
    draw_weather_widget(x, BAR_HEIGHT + 24 + CLOCK_H + WIDGET_GAP);
}

static bool on_clock_widget(int32_t px, int32_t py)
{
    int32_t x;
    const int32_t y = BAR_HEIGHT + 24;
    return widget_left(&x) && px >= x && px < x + WIDGET_W && py >= y && py < y + CLOCK_H;
}

static bool on_weather_widget(int32_t px, int32_t py)
{
    int32_t x;
    const int32_t y = BAR_HEIGHT + 24 + CLOCK_H + WIDGET_GAP;
    return widget_left(&x) && px >= x && px < x + WIDGET_W && py >= y && py < y + WEATHER_H;
}

/* GET wttr.in's one line; NULL, with the reason, on failure. */
static const char *fetch_weather(struct weather *out)
{
    net_ip ip;
    if (net_lookup("wttr.in", 0, DNS_PORT, &ip) != NET_LOOKUP_FOUND) {
        return "wttr.in not found";
    }
    const int connection = tcp_connect(ip, 80, 5000);
    if (connection < 0) {
        return "no connection to wttr.in";
    }
    struct http_url url = {"wttr.in", 80, WEATHER_PATH};
    char request[256];
    const size_t length = http_build_request(request, sizeof request, &url);
    static char data[2048];
    size_t size = 0;
    struct http_response response = {0};
    enum http_head head = HTTP_HEAD_INCOMPLETE;
    if (tcp_send(connection, request, length, 5000) == TCP_OK) {
        for (long n;
             size < sizeof data - 1 &&
             (n = tcp_receive(connection, data + size, sizeof data - 1 - size, 8000)) > 0;) {
            size += (size_t)n;
        }
        head = http_parse_head(data, size, &response);
    }
    tcp_close(connection);
    if (head != HTTP_HEAD_DONE || response.status != 200 || response.chunked) {
        return "no answer from wttr.in";
    }
    size_t body = size - response.head_size;
    if (response.content_length >= 0 && (size_t)response.content_length < body) {
        body = (size_t)response.content_length;
    }
    return weather_parse(data + response.head_size, body, out) ? NULL : "wttr.in: no weather";
}

static void redraw(void);

/* An address from DHCP: without one, fetching could only wait and fail. */
static bool network_up(void)
{
    uint8_t mac[6];
    struct net_config config;
    return net_info(mac, &config) && config.address != 0;
}

/* Fetch the weather (a few seconds at most): by itself when the desktop
 * opens and every half hour, or on W or a click on the widget. */
static void update_weather(void)
{
    set_status("Weather  -  ", "asking wttr.in");
    redraw();
    struct weather fresh;
    const char *why = fetch_weather(&fresh);
    const uint64_t wait_ms = why == NULL ? WEATHER_EVERY_MS : WEATHER_RETRY_MS;
    weather_next = pit_ticks() + wait_ms * 1000000ull / pit_tick_length_ns();
    char clock[48] = "";
    host->clock(clock, sizeof clock);
    size_t n = 0;
    const char *note = why != NULL ? why : "updated ";
    for (; note[n] != '\0' && n + 1 < sizeof weather_note; n++) {
        weather_note[n] = note[n];
    }
    for (size_t i = 0; why == NULL && strlen(clock) >= 16 && i < 5; i++) {
        weather_note[n++] = clock[11 + i];
    }
    weather_note[n] = '\0';
    if (why == NULL) {
        weather = fresh;
        weather_known = true;
    }
    console_write(why == NULL ? "[desktop] weather updated\n" : "[desktop] weather: ");
    if (why != NULL) {
        console_write(why);
        console_putc('\n');
    }
    select_icon(selected);
}

/* A button in a title bar, `n` from the right, with a mark on it. */
#define BUTTON_LEFT(win, n) ((win)->x + (win)->w - 30 - 24 * (n))
static void draw_button(const struct window *win, int32_t n, uint32_t color, char mark)
{
    const int32_t x = BUTTON_LEFT(win, n);
    round_rect(x, win->y + 8, 18, 18, 5, color, 255);
    draw_char(x + 4, win->y + 8, mark, 0xffffff);
}

static void draw_window_frame(enum action kind, const char *title, int32_t *body_x, int32_t *body_y,
                              int32_t *body_w)
{
    const struct window *win = &windows[kind];
    const int32_t x = win->x, y = win->y, w = win->w, h = win->h;
    const bool front = kind == shown;
    for (int32_t i = 0; i < 12; i++) { /* a soft shadow, right and below */
        const uint32_t alpha = (uint32_t)(120 - 10 * i);
        blend(x + w + i, y + 12, 1, h - 12 + i, 0x000000, alpha);
        blend(x + 12, y + h + i, w - 12 + i, 1, 0x000000, alpha);
    }
    round_rect(x - 1, y - 1, w + 2, h + 2, 10, front ? 0x5a6690 : 0x363e58, 255);
    round_rect(x, y, w, h, 9, 0x161a2a, 255);
    for (int32_t i = 0; i < TITLE_H; i++) { /* the title bar, shaded */
        static const int32_t inset[] = {6, 4, 3, 2, 1, 1};
        const int32_t in = i < 6 ? inset[i] : 0;
        fill(x + in, y + i, w - 2 * in, 1,
             front ? lerp(0x36406c, 0x1e2440, (uint32_t)i, TITLE_H) : 0x1a1f34);
    }
    fill(x, y + TITLE_H, w, 1, front ? THEME->accent : 0x363e58);
    draw_text(x + 14, y + 8, title, front ? 0xf2f4f8 : 0x8088a8, (size_t)(w - 110) / CELL_W);
    draw_button(win, 0, front ? 0xe84a4a : 0x4a5478, 'x');
    draw_button(win, 1, 0x4a5478, win->maximized ? 'o' : '+');
    draw_button(win, 2, 0x4a5478, '-');
    for (int32_t i = 0; i < 3 && !win->maximized; i++) { /* the grip that resizes it */
        fill(x + w - 6 - 4 * i, y + h - 6, 2, 2, 0x8088a8);
        fill(x + w - 6, y + h - 6 - 4 * i, 2, 2, 0x8088a8);
    }
    *body_x = x + 14;
    *body_y = y + TITLE_H + 10;
    *body_w = w - 28;
}

/* Where in a list of `count` lines the `rows` shown from `top` are. */
static void draw_scrollbar(enum action kind, size_t top, size_t rows, size_t count)
{
    if (count <= rows) {
        return;
    }
    const struct window *win = &windows[kind];
    const int32_t track = win->h - TITLE_H - 28;
    const int32_t length = track * (int32_t)rows / (int32_t)count;
    fill(win->x + win->w - 7, win->y + TITLE_H + 8 + track * (int32_t)top / (int32_t)count, 3,
         length < 12 ? 12 : length, 0x5a6690);
}

static void draw_files(void)
{
    char title[PATH_MAX + 16] = "Files - ";
    memcpy(title + 8, files_path, strlen(files_path) + 1);
    int32_t x, y, w;
    draw_window_frame(FILES, title, &x, &y, &w);
    const size_t rows = visible_rows(FILES);
    draw_scrollbar(FILES, entry_top, rows, entry_count);
    const bool programs = strcmp(files_path, "/bin") == 0;
    for (size_t r = 0; r < rows && entry_top + r < entry_count; r++) {
        const size_t i = entry_top + r;
        const int32_t row_y = y + (int32_t)r * ROW_H;
        if (i == entry_selected) {
            round_rect(x - 4, row_y - 1, w + 8, ROW_H, 5, 0x2c5aa8, 255);
        }
        const struct entry *e = &entries[i];
        draw_art(x, row_y + 2, e->directory ? ICON_FILES : (programs ? ICON_TERMINAL : ICON_FILE),
                 1);
        draw_text(x + 24, row_y + 1, e->name, e->directory ? 0x8cc4ff : 0xe8ecf4,
                  (size_t)(w - 24 - 130) / CELL_W);
        if (!e->directory) {
            char size[24];
            format_dec_u64(size, sizeof size, e->size);
            const int32_t sw = text_width(size);
            draw_text(x + w - sw - 4, row_y + 1, size, 0x9aa0b4, 20);
        }
    }
    if (entry_count == 0) {
        draw_text(x, y, "(empty)", 0x9aa0b4, 20);
    }
}

static void draw_text_window(enum action kind, const struct page *p)
{
    int32_t x, y, w;
    draw_window_frame(kind, icon_of(kind)->label, &x, &y, &w);
    const size_t rows = visible_rows(kind);
    const char *line = p->text;
    for (size_t r = 0; r < rows && line < p->text + p->length; r++) {
        /* The part before the first ':' is a label. */
        const char *colon = line;
        while (*colon != '\0' && *colon != '\n' && *colon != ':') {
            colon++;
        }
        const uint32_t color = r == 0 ? THEME->accent_text : 0xe8ecf4;
        if (*colon == ':' && r != 0) {
            const size_t label = (size_t)(colon - line) + 1;
            draw_text(x, y + (int32_t)r * ROW_H, line, 0x8cc4ff, label);
            const size_t room = (size_t)w / CELL_W;
            draw_text(x + (int32_t)label * CELL_W, y + (int32_t)r * ROW_H, colon + 1, color,
                      label < room ? room - label : 0);
        } else {
            draw_text(x, y + (int32_t)r * ROW_H, line, color, (size_t)w / CELL_W);
        }
        while (line < p->text + p->length && *line != '\n') {
            line++;
        }
        line++;
    }
}

/* What the Monitor and Tasks windows show, sampled once a second whether
 * they are open or not, so the graphs have a past to show. */
#define HISTORY 120 /* samples: two minutes */
struct series {
    uint32_t value[HISTORY]; /* a ring; the newest is before history_at */
};
static struct series cpu_series, memory_series, network_series;
static size_t history_at;
static uint32_t cpu_load[SMP_CPU_MAX]; /* percent, of each CPU */
static bool cpu_runs[SMP_CPU_MAX];
static struct sched_info tasks[SCHED_MAX_THREADS];
static uint32_t task_load[SCHED_MAX_THREADS]; /* percent of one CPU */
static size_t task_count;
static uint32_t task_selected; /* a thread's id */

static size_t append(char *out, size_t size, size_t n, const char *s)
{
    while (*s != '\0' && n + 1 < size) {
        out[n++] = *s++;
    }
    out[n] = '\0';
    return n;
}

static size_t append_number(char *out, size_t size, size_t n, uint64_t value)
{
    char digits[FORMAT_DEC_U64_BUFFER_SIZE];
    format_dec_u64(digits, sizeof digits, value);
    return append(out, size, n, digits);
}

static void sample(void)
{
    static struct sched_cpu_stats last_cpu[SMP_CPU_MAX];
    static uint64_t last_frames, last_ticks;
    uint64_t busy = 0, all = 0;
    for (unsigned int cpu = 0; cpu < SMP_CPU_MAX; cpu++) {
        struct sched_cpu_stats now;
        cpu_runs[cpu] = sched_cpu_stats(cpu, &now);
        if (!cpu_runs[cpu]) {
            continue;
        }
        const uint64_t b = now.busy_ticks - last_cpu[cpu].busy_ticks;
        const uint64_t a = b + now.idle_ticks - last_cpu[cpu].idle_ticks;
        cpu_load[cpu] = a == 0 ? 0 : (uint32_t)(b * 100 / a);
        busy += b;
        all += a;
        last_cpu[cpu] = now;
    }
    struct net_stats net;
    net_get_stats(&net);
    const uint64_t frames = net.frames_in + net.frames_out;
    const uint64_t total = pmm_tracked_page_count();
    cpu_series.value[history_at] = all == 0 ? 0 : (uint32_t)(busy * 100 / all);
    memory_series.value[history_at] =
        total == 0 ? 0 : (uint32_t)((total - pmm_free_page_count()) * 100 / total);
    network_series.value[history_at] = last_ticks == 0 ? 0 : (uint32_t)(frames - last_frames);
    last_frames = frames;
    history_at = (history_at + 1) % HISTORY;

    static struct sched_info before[SCHED_MAX_THREADS];
    const size_t before_count = task_count;
    memcpy(before, tasks, sizeof before);
    task_count = sched_list(tasks, SCHED_MAX_THREADS);
    const uint64_t ticks = pit_ticks(), passed = ticks - last_ticks;
    last_ticks = ticks;
    for (size_t i = 0; i < task_count; i++) {
        uint64_t ran = 0;
        for (size_t j = 0; j < before_count; j++) {
            if (before[j].id == tasks[i].id) {
                ran = tasks[i].ticks - before[j].ticks;
            }
        }
        const uint64_t load = passed == 0 ? 0 : ran * 100 / passed;
        task_load[i] = load > 100 ? 100 : (uint32_t)load;
    }
}

/* A series as a filled curve, the newest at the right; `top` is the value
 * at the upper edge. */
static void draw_graph(int32_t x, int32_t y, int32_t w, int32_t h, const char *title,
                       const char *value, const struct series *of, uint32_t top, uint32_t color)
{
    draw_text(x, y, title, 0x8cc4ff, (size_t)w / CELL_W);
    draw_text(x + w - text_width(value), y, value, 0xe8ecf4, (size_t)w / CELL_W);
    y += CELL_H + 2;
    h -= CELL_H + 2;
    fill(x, y, w, h, 0x0d1020);
    for (int32_t i = 1; i < 4; i++) {
        fill(x, y + h * i / 4, w, 1, 0x222840);
    }
    int32_t last = y + h;
    for (int32_t px = 0; px < w; px++) {
        /* Between two samples, a line. */
        const int32_t at = px * (HISTORY - 1) * 256 / (w > 1 ? w - 1 : 1);
        const size_t i = (history_at + (size_t)(at >> 8)) % HISTORY;
        const int32_t a = (int32_t)of->value[i];
        const int32_t b = (at >> 8) + 1 < HISTORY ? (int32_t)of->value[(i + 1) % HISTORY] : a;
        int64_t v = (int64_t)a * 256 + (int64_t)(b - a) * (at & 255);
        v = v > (int64_t)top * 256 ? (int64_t)top * 256 : v;
        const int32_t line = y + h - 2 - (int32_t)(v * (h - 4) / ((int64_t)top * 256));
        blend(x + px, line, 1, y + h - line, color, 70);
        const int32_t from = last < line && px > 0 ? last : line;
        const int32_t to = last > line && px > 0 ? last : line;
        fill(x + px, from, 1, to - from + 2, color);
        last = line;
    }
}

static void draw_monitor(void)
{
    int32_t x, y, w;
    draw_window_frame(MONITOR, "Monitor", &x, &y, &w);
    const int32_t h = windows[MONITOR].h - TITLE_H - 20;
    const int32_t meters = 26; /* a bar for each CPU, under the graphs */
    const int32_t each = (h - meters) / 3;
    const size_t newest = (history_at + HISTORY - 1) % HISTORY;
    char value[48];
    size_t n = append_number(value, sizeof value, 0, cpu_series.value[newest]);
    append(value, sizeof value, n, "%");
    draw_graph(x, y, w, each - 8, "Processor", value, &cpu_series, 100, THEME->accent);

    const uint64_t total = pmm_tracked_page_count(), used = total - pmm_free_page_count();
    n = append_number(value, sizeof value, 0, used / 256);
    n = append(value, sizeof value, n, " of ");
    n = append_number(value, sizeof value, n, total / 256);
    append(value, sizeof value, n, " MiB");
    draw_graph(x, y + each, w, each - 8, "Memory", value, &memory_series, 100, 0x8cc4ff);

    uint32_t top = 10; /* the network's scale follows its traffic */
    for (size_t i = 0; i < HISTORY; i++) {
        top = network_series.value[i] > top ? network_series.value[i] : top;
    }
    n = append_number(value, sizeof value, 0, network_series.value[newest]);
    append(value, sizeof value, n, " frames/s");
    draw_graph(x, y + 2 * each, w, each - 8, "Network", value, &network_series, top, 0xfacc3c);

    int32_t count = 0;
    for (size_t cpu = 0; cpu < SMP_CPU_MAX; cpu++) {
        count += cpu_runs[cpu];
    }
    const int32_t bar = w / (count > 0 ? count : 1);
    int32_t left = x;
    for (size_t cpu = 0; cpu < SMP_CPU_MAX; cpu++) {
        if (cpu_runs[cpu]) {
            fill(left, y + h - 14, bar - 4, 10, 0x0d1020);
            fill(left, y + h - 14, (bar - 4) * (int32_t)cpu_load[cpu] / 100, 10, THEME->accent);
            left += bar;
        }
    }
}

static const char *state_name(const struct sched_info *t)
{
    switch (t->state) {
    case SCHED_READY:
        return "running";
    case SCHED_SLEEPING:
        return "sleeping";
    case SCHED_BLOCKED:
        return "blocked";
    default:
        return "ended";
    }
}

static void draw_tasks(void)
{
    int32_t x, y, w;
    draw_window_frame(TASKS, "Tasks", &x, &y, &w);
    draw_text(x, y, "  id  name", THEME->accent_text, 20);
    draw_text(x + 22 * CELL_W, y, "state", THEME->accent_text, 8);
    draw_text(x + 32 * CELL_W, y, "cpu", THEME->accent_text, 8);
    const size_t rows = visible_rows(TASKS) - 1;
    for (size_t i = 0; i < task_count && i < rows; i++) {
        const int32_t row_y = y + (int32_t)(i + 1) * ROW_H;
        if (tasks[i].id == task_selected) {
            round_rect(x - 4, row_y - 1, w + 8, ROW_H, 5, 0x2c5aa8, 255);
        }
        char number[FORMAT_DEC_U64_BUFFER_SIZE];
        format_dec_u64(number, sizeof number, tasks[i].id);
        draw_text(x + 4 * CELL_W - text_width(number), row_y + 1, number, 0x9aa0b4, 10);
        draw_text(x + 6 * CELL_W, row_y + 1, tasks[i].name, 0xe8ecf4, SCHED_NAME_MAX);
        draw_text(x + 22 * CELL_W, row_y + 1, state_name(&tasks[i]), 0x9aa0b4, 9);
        const size_t n = append_number(number, sizeof number, 0, task_load[i]);
        append(number, sizeof number, n, "%");
        draw_text(x + 36 * CELL_W - text_width(number), row_y + 1, number, 0xe8ecf4, 5);
        const int32_t room = w - 37 * CELL_W;
        if (room > 20) {
            fill(x + 37 * CELL_W, row_y + 6, room, 8, 0x0d1020);
            fill(x + 37 * CELL_W, row_y + 6, room * (int32_t)task_load[i] / 100, 8, THEME->accent);
        }
    }
}

static int calendar_year, calendar_month; /* the month shown */

static void draw_calendar(const char *clock)
{
    char title[48];
    size_t n = append(title, sizeof title, 0, calendar_month_name(calendar_month));
    n = append(title, sizeof title, n, " ");
    append_number(title, sizeof title, n, (uint64_t)calendar_year);
    int32_t x, y, w;
    draw_window_frame(CALENDAR, title, &x, &y, &w);
    int year = 0, month = 0, today = 0;
    parse_date(clock, &year, &month, &today);
    const int32_t cell_w = w / 7, cell_h = (windows[CALENDAR].h - TITLE_H - 20 - ROW_H) / 6;
    static const char *const days[] = {"Su", "Mo", "Tu", "We", "Th", "Fr", "Sa"};
    for (int32_t d = 0; d < 7; d++) {
        draw_text(x + d * cell_w + (cell_w - 2 * CELL_W) / 2, y, days[d], THEME->accent_text, 2);
    }
    const int first = calendar_weekday(calendar_year, calendar_month, 1);
    for (int day = 1; day <= calendar_days_in_month(calendar_year, calendar_month); day++) {
        const int32_t at = first + day - 1;
        const int32_t cell_x = x + at % 7 * cell_w, cell_y = y + ROW_H + at / 7 * cell_h;
        const bool is_today = day == today && month == calendar_month && year == calendar_year;
        if (is_today) {
            round_rect(cell_x + 2, cell_y + 2, cell_w - 4, cell_h - 4, 8, THEME->accent, 255);
        }
        char number[FORMAT_DEC_U64_BUFFER_SIZE];
        format_dec_u64(number, sizeof number, (uint64_t)day);
        draw_text(cell_x + (cell_w - text_width(number)) / 2, cell_y + (cell_h - CELL_H) / 2,
                  number,
                  is_today                     ? 0x10131c
                  : at % 7 == 0 || at % 7 == 6 ? 0x8cc4ff
                                               : 0xe8ecf4,
                  2);
    }
}

#define THEME_ROW 44

static void draw_themes(void)
{
    int32_t x, y, w;
    draw_window_frame(THEMES, "Themes", &x, &y, &w);
    for (size_t i = 0; i < THEME_COUNT; i++) {
        const struct theme *t = &themes[i];
        const int32_t row_y = y + (int32_t)i * THEME_ROW;
        if (i == theme_chosen) {
            round_rect(x - 4, row_y - 2, w + 8, THEME_ROW - 2, 6, 0x2c5aa8, 255);
        }
        const uint32_t colors[] = {t->sky_top, t->sky_bottom, t->high, t->low, t->accent};
        for (int32_t c = 0; c < 5; c++) {
            round_rect(x + 6 + c * 30, row_y + 6, 26, 26, 6, colors[c], 255);
        }
        draw_text(x + 172, row_y + 10, t->name, 0xf2f4f8, 20);
    }
}

/* The calculator: what is typed, above it what was last worked out, and
 * buttons for the mouse. Any expression of lib/text/expr.h can be typed. */
static char calc_text[40], calc_last[80];
static bool calc_done; /* calc_text is a result: a digit starts anew */
#define CALC_COLUMNS 4
#define CALC_ROWS    5
#define CALC_DISPLAY 64
static const char calc_buttons[] = "789/456*123-0()+C<%=";

/* Button `i`'s place in the window. */
static void calc_button_position(size_t i, int32_t *x, int32_t *y, int32_t *w, int32_t *h)
{
    const struct window *win = &windows[CALCULATOR];
    *w = (win->w - 28) / CALC_COLUMNS;
    *h = (win->h - TITLE_H - 20 - CALC_DISPLAY) / CALC_ROWS;
    *x = win->x + 14 + (int32_t)(i % CALC_COLUMNS) * *w;
    *y = win->y + TITLE_H + 10 + CALC_DISPLAY + (int32_t)(i / CALC_COLUMNS) * *h;
}

static void draw_calculator(void)
{
    int32_t x, y, w;
    draw_window_frame(CALCULATOR, "Calculator", &x, &y, &w);
    round_rect(x, y, w, CALC_DISPLAY - 8, 6, 0x0c0f1a, 255);
    const size_t fits = (size_t)(w - 16) / CELL_W;
    const size_t length = strlen(calc_text);
    draw_text(x + 8, y + 6, calc_last, 0x8088a8, fits);
    draw_text(x + 8, y + 30, length > fits ? calc_text + (length - fits) : calc_text, 0xf2f4f8,
              fits);
    for (size_t i = 0; i < sizeof calc_buttons - 1; i++) {
        int32_t at_x, at_y, button_w, button_h;
        calc_button_position(i, &at_x, &at_y, &button_w, &button_h);
        const char c = calc_buttons[i];
        round_rect(at_x + 2, at_y + 2, button_w - 4, button_h - 4, 6,
                   c == '='               ? THEME->accent
                   : c >= '0' && c <= '9' ? 0x3a4670
                                          : 0x262d4a,
                   255);
        draw_char(at_x + (button_w - CELL_W) / 2, at_y + (button_h - CELL_H) / 2, c,
                  c == '=' ? 0x10131c : 0xf2f4f8);
    }
}

static void redraw(void)
{
    memcpy(back, wallpaper, (size_t)width * height * sizeof *back);
    draw_icons();
    char clock[48] = "";
    host->clock(clock, sizeof clock);
    draw_widgets(clock);
    for (size_t i = 0; i < stack_count; i++) {
        if (!visible(stack[i])) {
            continue;
        }
        switch (stack[i]) {
        case FILES:
            draw_files();
            break;
        case SYSTEM:
            draw_text_window(SYSTEM, &system_page);
            break;
        case NETWORK:
            draw_text_window(NETWORK, &network_page);
            break;
        case MONITOR:
            draw_monitor();
            break;
        case TASKS:
            draw_tasks();
            break;
        case CALENDAR:
            draw_calendar(clock);
            break;
        case THEMES:
            draw_themes();
            break;
        case CALCULATOR:
            draw_calculator();
            break;
        case LEAVE:
        case RUN:
            break;
        }
    }
    draw_bars();
    present();
}

/* ---- Windows' contents ------------------------------------------------- */

static uint64_t network_checksum(void)
{
    page = &network_page;
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < page->length; i++) {
        h = (h ^ (uint8_t)page->text[i]) * 1099511628211ull;
    }
    return h;
}

static void add_text(const char *s)
{
    while (*s != '\0' && page->length + 1 < TEXT_MAX) {
        page->text[page->length++] = *s++;
    }
    page->text[page->length] = '\0';
}

static void add_file(const char *path)
{
    void *data;
    size_t size;
    if (vfs_read_all(path, &data, &size) != VFS_OK) {
        return;
    }
    for (size_t i = 0; i < size && page->length + 1 < TEXT_MAX; i++) {
        page->text[page->length++] = ((const char *)data)[i];
    }
    page->text[page->length] = '\0';
    kfree(data);
}

static void add_number(uint64_t n)
{
    char digits[24];
    format_dec_u64(digits, sizeof digits, n);
    add_text(digits);
}

static void fill_system(void)
{
    page = &system_page;
    page->length = 0;
    add_file("/proc/version");
    add_text("\n");
    add_file("/proc/cpuinfo");
    add_file("/proc/meminfo");
    add_text("uptime:    ");
    void *data;
    size_t size;
    if (vfs_read_all("/proc/uptime", &data, &size) == VFS_OK) {
        for (size_t i = 0; i < size && ((char *)data)[i] != '\n' && page->length + 1 < TEXT_MAX;
             i++) {
            page->text[page->length++] = ((char *)data)[i];
        }
        page->text[page->length] = '\0';
        kfree(data);
    }
    add_text(" seconds\n");
    struct battery_state b;
    battery_read(&b);
    add_text("battery:   ");
    if (b.present) {
        add_number(b.percent);
        add_text(b.charging ? "%, charging" : "%");
    } else {
        add_text("none");
    }
    add_text(b.on_ac ? ", on AC power\n" : ", on battery power\n");
    char label[12];
    uint64_t total, free_bytes;
    if (vfs_disk_usage(label, &total, &free_bytes)) {
        add_text("disk:      ");
        add_text(vfs_disk_type());
        add_text(" \"");
        add_text(label);
        add_text("\", ");
        add_number(free_bytes / 1024 / 1024);
        add_text(" MiB free of ");
        add_number(total / 1024 / 1024);
        add_text(" MiB\n");
    } else {
        add_text("disk:      none mounted\n");
    }
}

static char network_result[160]; /* what P or R did last */

static void add_ip(net_ip ip)
{
    char t[NET_IP_TEXT_SIZE];
    net_format_ip(ip, t);
    add_text(t);
}

static unsigned int prefix_length(net_ip mask)
{
    unsigned int n = 0;
    while (n < 32 && (mask & (0x80000000u >> n))) {
        n++;
    }
    return n;
}

static void fill_network(void)
{
    page = &network_page;
    page->length = 0;
    add_text("This computer on the network\n");
    uint8_t mac[6];
    struct net_config config;
    if (!net_info(mac, &config)) {
        add_text("card:      none found\n");
        return;
    }
    char m[NET_MAC_TEXT_SIZE];
    net_format_mac(mac, m);
    add_text("address:   ");
    add_ip(config.address);
    add_text("/");
    add_number(prefix_length(config.netmask));
    add_text("\ngateway:   ");
    add_ip(config.gateway);
    add_text("\ndns:       ");
    add_ip(config.dns);
    add_text("\nmac:       ");
    add_text(m);
    struct net_stats st;
    net_get_stats(&st);
    add_text("\n\nTraffic\nframes:    ");
    add_number(st.frames_in);
    add_text(" in, ");
    add_number(st.frames_out);
    add_text(" out\nreceived:  ARP ");
    add_number(st.arp_in);
    add_text(", ICMP ");
    add_number(st.icmp_in);
    add_text(", UDP ");
    add_number(st.udp_in);
    add_text(", TCP ");
    add_number(st.tcp_in);
    add_text(", other ");
    add_number(st.ignored);
    add_text("\n\nNeighbors\n");
    net_ip ips[8];
    uint8_t macs[8][6];
    const size_t n = net_arp_entries(ips, macs, 8);
    for (size_t i = 0; i < n && i < 8; i++) {
        net_format_mac(macs[i], m);
        add_ip(ips[i]);
        add_text("  ");
        add_text(m);
        add_text("\n");
    }
    if (n == 0) {
        add_text("(none)\n");
    }
    add_text("\nConnections\n");
    const size_t before = page->length;
    add_file("/proc/tcp");
    if (page->length == before) {
        add_text("(none)\n");
    }
    if (network_result[0] != '\0') {
        add_text("\nlast:      ");
        add_text(network_result);
        add_text("\n");
    }
}

static void set_result(const char *a, const char *b, const char *c)
{
    size_t n = 0;
    const char *parts[] = {a, b, c};
    for (size_t i = 0; i < 3; i++) {
        for (const char *p = parts[i]; p != NULL && *p != '\0' && n + 1 < sizeof network_result;
             p++) {
            network_result[n++] = *p;
        }
    }
    network_result[n] = '\0';
    console_write("[desktop] ");
    console_write(network_result);
    console_putc('\n');
}

static void redraw(void);

/* P: ping the gateway four times. */
static void ping_gateway(void)
{
    uint8_t mac[6];
    struct net_config config;
    if (!net_info(mac, &config)) {
        return;
    }
    char ip[NET_IP_TEXT_SIZE];
    net_format_ip(config.gateway, ip);
    set_status("Network  -  pinging ", ip);
    redraw();
    unsigned int replies = 0;
    uint64_t total = 0;
    for (uint16_t i = 0; i < 4; i++) {
        uint64_t rtt;
        uint8_t ttl;
        if (net_ping(config.gateway, (uint16_t)(i + 1), 1000, &rtt, &ttl)) {
            replies++;
            total += rtt;
        }
    }
    char counts[64];
    size_t k = 0;
    counts[k++] = ':';
    counts[k++] = ' ';
    counts[k++] = (char)('0' + replies);
    const char *of = " of 4 replies";
    for (const char *p = of; *p != '\0'; p++) {
        counts[k++] = *p;
    }
    if (replies != 0) {
        const char *avg = ", average ";
        for (const char *p = avg; *p != '\0'; p++) {
            counts[k++] = *p;
        }
        k += format_dec_u64(counts + k, sizeof counts - k - 4, total / replies);
        counts[k++] = ' ';
        counts[k++] = 'm';
        counts[k++] = 's';
    }
    counts[k] = '\0';
    set_result("ping ", ip, counts);
}

/* R: ask the DHCP server for the address again. */
static void renew_address(void)
{
    set_status("Network  -  ", "asking the DHCP server");
    redraw();
    uint8_t mac[6];
    struct net_config config;
    if (net_dhcp() && net_info(mac, &config)) {
        char ip[NET_IP_TEXT_SIZE];
        net_format_ip(config.address, ip);
        set_result("DHCP: address ", ip, " renewed");
    } else {
        set_result("DHCP: ", "no answer; the address is kept", NULL);
    }
}

#define NETWORK_KEYS "  -  P: ping gateway  R: renew address  Esc: close"

static void network_key(char key)
{
    if (key == 'p' || key == 'P') {
        ping_gateway();
    } else if (key == 'r' || key == 'R') {
        renew_address();
    } else {
        return;
    }
    fill_network();
    set_status("Network", NETWORK_KEYS);
}

static void add_entry(void *context, const char *name, bool directory, uint64_t size)
{
    (void)context;
    if (entry_count == FILES_MAX) {
        return;
    }
    struct entry *e = &entries[entry_count++];
    size_t n = 0;
    for (; name[n] != '\0' && n + 1 < NAME_MAX; n++) {
        e->name[n] = name[n];
    }
    e->name[n] = '\0';
    e->directory = directory;
    e->size = size;
}

/* The full path of `e`; false (and said so) if it is too long. */
static bool entry_path(const struct entry *e, char out[PATH_MAX])
{
    const size_t n = append(out, PATH_MAX, append(out, PATH_MAX, 0, files_path),
                            strlen(files_path) > 1 ? "/" : "");
    if (n + strlen(e->name) >= PATH_MAX) {
        set_status("The path is too long: ", e->name);
        return false;
    }
    append(out, PATH_MAX, n, e->name);
    return true;
}

static void files_status(void)
{
    if (entry_count == 0) {
        set_status(files_path, " is empty  -  Backspace: up  Esc: close");
        return;
    }
    const struct entry *e = &entries[entry_selected];
    char line[128];
    size_t n = 0;
    for (const char *p = e->name; *p != '\0' && n < 60; p++) {
        line[n++] = *p;
    }
    line[n] = '\0';
    if (e->directory) {
        set_status(line, "/  -  Enter: open  Backspace: up  Esc: close");
    } else {
        char size[24];
        format_dec_u64(size, sizeof size, e->size);
        line[n++] = ' ';
        line[n++] = ' ';
        for (const char *p = size; *p != '\0'; p++) {
            line[n++] = *p;
        }
        line[n] = '\0';
        set_status(line, " bytes  -  Enter: open  Backspace: up  Esc: close");
    }
}

static void open_folder(const char *path)
{
    size_t n = strlen(path);
    if (n + 1 > PATH_MAX) {
        return;
    }
    memcpy(files_path, path, n + 1);
    entry_count = entry_selected = entry_top = 0;
    vfs_list(files_path, add_entry, NULL);
    /* Folders first, each part by name (FAT lists in the disk's order). */
    for (size_t i = 1; i < entry_count; i++) {
        const struct entry e = entries[i];
        size_t at = i;
        for (; at > 0; at--) {
            const struct entry *before = &entries[at - 1];
            if (before->directory != e.directory ? before->directory
                                                 : strcmp(before->name, e.name) <= 0) {
                break;
            }
            entries[at] = *before;
        }
        entries[at] = e;
    }
    console_write("[desktop] Files: ");
    console_write(files_path);
    console_putc('\n');
    files_status();
}

static void folder_up(void)
{
    size_t n = strlen(files_path);
    if (n <= 1) {
        return;
    }
    while (n > 0 && files_path[n - 1] != '/') {
        n--;
    }
    char parent[PATH_MAX];
    memcpy(parent, files_path, n);
    parent[n > 1 ? n - 1 : 1] = '\0';
    open_folder(parent);
}

/* ---- Doing things ------------------------------------------------------ */

/* How often the clock, the battery and the network page are looked at
 * while nothing happens: 0.32 s at 100 Hz. */
#define REFRESH_TICKS 32

/* Wait for a key, or a click of the mouse (*key is then 0). */
static void wait_key_or_click(char *key)
{
    for (;;) {
        wait_prepare(&input_wait); /* before the checks: kernel/sched/waitq.h */
        if (host->poll_key(key)) {
            break;
        }
        if (have_mouse) {
            struct mouse_state m;
            mouse_take(&m);
            if (m.left_clicks != 0) {
                *key = 0;
                break;
            }
        }
        wait_sleep(host->idle_ticks());
    }
    wait_finish(&input_wait);
}

/* Run `what` (host->run, host->edit) on the text console. */
static void on_console(void (*what)(const char *), const char *argument, bool wait)
{
    screen_give(sched_current_id()); /* the command may take it */
    shown_valid = false;             /* the console draws over the desktop */
    console_clear();
    what(argument);
    if (wait) {
        console_write("\n(press any key to go back to the desktop)");
        char key;
        wait_key_or_click(&key);
        console_putc('\n');
    }
    if (have_mouse) { /* what the mouse did meanwhile was for the program */
        struct mouse_state m;
        mouse_take(&m);
    }
    while (!screen_take()) { /* a program left in the background has it */
        sched_sleep(REFRESH_TICKS);
    }
}

static void select_icon(size_t i)
{
    selected = i;
    set_status(icons[i].about, "  -  Enter: open  Esc: terminal");
}

/* The status bar, for what has the keys. */
static void show_status(void)
{
    confirming = NOTHING;
    switch (shown) {
    case LEAVE:
    case RUN:
        select_icon(selected);
        break;
    case FILES:
        files_status();
        break;
    case SYSTEM:
        set_status("System", "  -  Esc: close");
        break;
    case NETWORK:
        set_status("Network", NETWORK_KEYS);
        break;
    case MONITOR:
        set_status("Monitor", "  -  the last two minutes  -  Esc: close");
        break;
    case TASKS:
        set_status("Tasks", "  -  Up, Down: choose  Delete: end it  Esc: close");
        break;
    case CALENDAR:
        set_status("Calendar", "  -  Left, Right: month  Home: today  Esc: close");
        break;
    case THEMES:
        set_status(THEME->name, "  -  Up, Down: change  Esc: close");
        break;
    case CALCULATOR:
        set_status("Calculator", "  -  Enter: work it out  C: clear  Esc: close");
        break;
    }
}

static void unstack(enum action kind)
{
    size_t n = 0;
    for (size_t i = 0; i < stack_count; i++) {
        if (stack[i] != kind) {
            stack[n++] = stack[i];
        }
    }
    stack_count = n;
}

/* Give the keys to `kind`: a window, brought to the top (opened, if it was
 * not), or the icons (LEAVE). */
static void focus(enum action kind)
{
    dragging = NO_DRAG;
    shown = kind;
    if (kind != LEAVE) {
        if (!windows[kind].open) {
            place_window(kind);
        }
        windows[kind].minimized = false;
        unstack(kind);
        stack[stack_count++] = kind;
    }
    show_status();
}

/* To the topmost window still visible, or the icons. */
static void focus_top(void)
{
    for (size_t i = stack_count; i > 0; i--) {
        if (visible(stack[i - 1])) {
            focus(stack[i - 1]);
            return;
        }
    }
    focus(LEAVE);
}

static void close_window(enum action kind)
{
    windows[kind].open = false;
    unstack(kind);
    focus_top();
}

static void minimize(enum action kind)
{
    windows[kind].minimized = true;
    focus_top();
}

static void keep_in_view(void);

static void toggle_maximized(enum action kind)
{
    struct window *win = &windows[kind];
    if (win->maximized) {
        win->x = win->old_x;
        win->y = win->old_y;
        win->w = win->old_w;
        win->h = win->old_h;
    } else {
        win->old_x = win->x;
        win->old_y = win->y;
        win->old_w = win->w;
        win->old_h = win->h;
        win->x = 0;
        win->y = BAR_HEIGHT;
        win->w = (int32_t)width;
        win->h = (int32_t)height - 2 * BAR_HEIGHT;
    }
    win->maximized = !win->maximized;
    keep_in_view();
}

static int32_t clamp(int32_t v, int32_t low, int32_t high)
{
    return v > high ? (high < low ? low : high) : (v < low ? low : v);
}

/* Move or resize the topmost window to the pointer, its title bar never
 * out of reach. */
static void drag(void)
{
    struct window *win = &windows[shown];
    if (dragging == MOVE) {
        win->x = clamp(pointer_x - grab_x, 120 - win->w, (int32_t)width - 60);
        win->y = clamp(pointer_y - grab_y, BAR_HEIGHT, (int32_t)height - BAR_HEIGHT - TITLE_H);
    } else {
        win->w = clamp(pointer_x + grab_x - win->x, 360, (int32_t)width);
        win->h = clamp(pointer_y + grab_y - win->y, 260, (int32_t)height - 2 * BAR_HEIGHT);
        keep_in_view();
    }
}

static void show_month(const char *clock)
{
    int day;
    if (!parse_date(clock, &calendar_year, &calendar_month, &day)) {
        calendar_year = 2026; /* the clock is not set: some month to start from */
        calendar_month = 1;
    }
}

static void log_window(const char *label)
{
    console_write("[desktop] ");
    console_write(label);
    console_putc('\n');
}

/* Open a window, or bring it up, with what it shows made anew. */
static void open_window(enum action kind)
{
    focus(kind);
    switch (kind) {
    case FILES:
        open_folder(files_path); /* logs the folder */
        return;
    case SYSTEM:
        fill_system();
        break;
    case NETWORK:
        fill_network();
        break;
    case CALENDAR: {
        char clock[48] = "";
        host->clock(clock, sizeof clock);
        show_month(clock);
        break;
    }
    case MONITOR:
    case TASKS:
    case THEMES:
    case CALCULATOR:
    case LEAVE:
    case RUN:
        break;
    }
    log_window(icon_of(kind)->label);
}

/* Open the selected icon. False to leave the desktop. */
static bool open_icon(void)
{
    const struct icon *icon = &icons[selected];
    if (icon->action == LEAVE) {
        return false;
    }
    if (icon->action != RUN) {
        open_window(icon->action);
        return true;
    }
    console_write("[desktop] running ");
    console_write(icon->command);
    console_putc('\n');
    on_console(host->run, icon->command, icon->wait);
    return true;
}

/* The chosen theme's name is kept in the user's home directory. */
static const char *theme_path(void)
{
    static char path[USERS_HOME_SIZE + 12];
    users_home(path);
    memcpy(path + strlen(path), "/theme.txt", 11);
    return path;
}

static void choose_theme(size_t i)
{
    theme_chosen = i;
    draw_wallpaper();
    show_status();
    console_write("[desktop] theme: ");
    console_write(THEME->name);
    console_putc('\n');
    const enum vfs_error error = vfs_write(theme_path(), THEME->name, strlen(THEME->name), false);
    if (error != VFS_OK) {
        set_status("The theme is not kept: ", vfs_error_name(error));
    }
}

static void load_theme(void)
{
    char name[16] = "";
    size_t size;
    if (vfs_read(theme_path(), 0, name, sizeof name - 1, &size) != VFS_OK) {
        return;
    }
    name[size] = '\0';
    for (size_t i = 0; i < THEME_COUNT; i++) {
        if (strcmp(name, themes[i].name) == 0) {
            theme_chosen = i;
        }
    }
}

static void themes_key(uint8_t k)
{
    if (k == KEY_CODE_UP && theme_chosen > 0) {
        choose_theme(theme_chosen - 1);
    } else if (k == KEY_CODE_DOWN && theme_chosen + 1 < THEME_COUNT) {
        choose_theme(theme_chosen + 1);
    }
}

static void calc_evaluate(void)
{
    if (calc_text[0] == '\0') {
        return;
    }
    const struct expr_result r = expr_evaluate(calc_text);
    size_t n = append(calc_last, sizeof calc_last, 0, calc_text);
    if (r.error != EXPR_OK) {
        append(calc_last, sizeof calc_last, 0, expr_error_name(r.error));
        log_window(calc_last);
        return; /* what was typed stays, to be put right */
    }
    n = append(calc_last, sizeof calc_last, n, " = ");
    const bool negative = r.value < 0;
    const size_t at = append(calc_text, sizeof calc_text, 0, negative ? "-" : "");
    append_number(calc_text, sizeof calc_text, at,
                  negative ? 0 - (uint64_t)r.value : (uint64_t)r.value);
    append(calc_last, sizeof calc_last, n, calc_text);
    log_window(calc_last);
    calc_done = true;
}

static void calc_key(char key)
{
    size_t n = strlen(calc_text);
    if (key == '\n' || key == '\r' || key == '=') {
        calc_evaluate();
    } else if (key == 'C') {
        calc_text[0] = calc_last[0] = '\0';
    } else if (key == '\b' || key == 0x7f) {
        calc_text[n - (n > 0)] = '\0';
        calc_done = false;
    } else if (key > ' ' && key < 0x7f) {
        if (calc_done && key >= '0' && key <= '9') {
            n = 0;
        }
        calc_done = false;
        if (n + 1 < sizeof calc_text) {
            calc_text[n] = key;
            calc_text[n + 1] = '\0';
        }
    }
}

static void calendar_key(uint8_t k)
{
    if (k == KEY_CODE_LEFT && calendar_year > 1900) {
        calendar_month--;
    } else if (k == KEY_CODE_RIGHT && calendar_year < 2200) {
        calendar_month++;
    } else if (k == KEY_CODE_HOME) {
        char clock[48] = "";
        host->clock(clock, sizeof clock);
        show_month(clock);
    }
    if (calendar_month < 1) {
        calendar_month = 12;
        calendar_year--;
    } else if (calendar_month > 12) {
        calendar_month = 1;
        calendar_year++;
    }
}

/* Ask before ending a thread or deleting a file. */
static void ask(int what, const char *verb, const char *name)
{
    char line[96];
    size_t n = append(line, sizeof line, 0, verb);
    append(line, sizeof line, n, name);
    set_status(line, "?  -  Y: yes  any other key: no");
    confirming = what;
}

static void tasks_key(uint8_t k)
{
    size_t i = 0;
    while (i < task_count && tasks[i].id != task_selected) {
        i++;
    }
    if (task_count == 0) {
        return;
    }
    if (i == task_count) { /* it ended, or none was chosen yet */
        task_selected = tasks[0].id;
    } else if (k == KEY_CODE_UP && i > 0) {
        task_selected = tasks[i - 1].id;
    } else if (k == KEY_CODE_DOWN && i + 1 < task_count) {
        task_selected = tasks[i + 1].id;
    } else if (k == KEY_CODE_DELETE) {
        if (task_selected == sched_current_id()) {
            set_status("Tasks  -  ", "the shell, which runs the desktop, cannot be ended");
        } else {
            ask(END_TASK, "End ", tasks[i].name);
        }
        return;
    }
    show_status();
}

/* The answer to ask(). */
static void confirm(char key)
{
    const int what = confirming;
    confirming = NOTHING;
    if (key != 'y' && key != 'Y') {
        show_status();
    } else if (what == END_TASK) {
        const bool ended = sched_kill(task_selected);
        console_write(ended ? "[desktop] ended a task\n" : "[desktop] no such task\n");
        set_status("Tasks  -  ", ended ? "asked to end" : "it is gone already");
    } else if (what == DELETE_FILE && entry_count != 0) {
        char path[PATH_MAX];
        if (!entry_path(&entries[entry_selected], path)) {
            return;
        }
        const size_t at = entry_selected;
        const enum vfs_error error = vfs_remove(path, "/");
        open_folder(files_path);
        entry_selected = at < entry_count ? at : (entry_count != 0 ? entry_count - 1 : 0);
        keep_in_view();
        files_status();
        if (error != VFS_OK) {
            set_status("Not deleted: ", vfs_error_name(error));
        }
    }
}

/* Files: scroll so that the selected line shows. */
static void keep_in_view(void)
{
    const size_t rows = visible_rows(FILES);
    if (entry_selected < entry_top) {
        entry_top = entry_selected;
    } else if (entry_selected >= entry_top + rows) {
        entry_top = entry_selected - rows + 1;
    }
}

static void files_key(char key)
{
    const size_t rows = visible_rows(FILES);
    const uint8_t k = (uint8_t)key;
    if (k == KEY_CODE_UP && entry_selected > 0) {
        entry_selected--;
    } else if (k == KEY_CODE_DOWN && entry_selected + 1 < entry_count) {
        entry_selected++;
    } else if (k == KEY_CODE_PAGE_DOWN) {
        entry_selected = entry_selected + rows < entry_count ? entry_selected + rows
                                                             : (entry_count ? entry_count - 1 : 0);
    } else if (k == KEY_CODE_PAGE_UP) {
        entry_selected = entry_selected > rows ? entry_selected - rows : 0;
    } else if (k == KEY_CODE_HOME) {
        entry_selected = 0;
    } else if (k == KEY_CODE_END) {
        entry_selected = entry_count != 0 ? entry_count - 1 : 0;
    } else if (k == KEY_CODE_DELETE && entry_count != 0) {
        ask(DELETE_FILE, "Delete ", entries[entry_selected].name);
        return;
    } else if (key == BACKSPACE || key == DELETE_KEY) {
        folder_up();
        return;
    } else if ((key == '\n' || key == '\r') && entry_count != 0) {
        const struct entry *e = &entries[entry_selected];
        char path[PATH_MAX];
        if (!entry_path(e, path)) {
            return;
        }
        if (e->directory) {
            open_folder(path);
            return;
        }
        /* A program runs; any other file opens in the editor. */
        const bool program = strcmp(files_path, "/bin") == 0;
        console_write(program ? "[desktop] running " : "[desktop] editing ");
        console_write(program ? e->name : path);
        console_putc('\n');
        on_console(program ? host->run : host->edit, program ? e->name : path, program);
        open_folder(files_path); /* it may have changed */
        return;
    }
    keep_in_view();
    files_status();
}

/* Handle a key. False to leave the desktop. */
static bool handle_key(char key)
{
    key = (uint8_t)key == KEY_CODE_ALT_TAB ? '\t' : key;
    const uint8_t k = (uint8_t)key;
    if (confirming != NOTHING) {
        confirm(key);
        return true;
    }
    if (shown == CALCULATOR && key != ESC && key != '\t') {
        calc_key(key); /* digits too: they are not the taskbar's here */
        return true;
    }
    if (key >= '0' && key <= '9') { /* 0: the icons; 1...: the taskbar's windows */
        const enum action kind = key == '0' ? LEAVE : nth_window((size_t)(key - '1'));
        if (key == '0' || kind != LEAVE) {
            focus(kind);
        }
        return true;
    }
    if (shown != LEAVE) {
        if (key == ESC) {
            close_window(shown);
        } else if (key == '\t') { /* the lowest one comes up, so Tab goes round */
            size_t i = 0;
            while (!visible(stack[i])) {
                i++;
            }
            focus(stack[i]);
        } else if (key == 'm' || key == 'M') {
            minimize(shown);
        } else if (key == 'f' || key == 'F') {
            toggle_maximized(shown);
        } else if (shown == FILES) {
            files_key(key);
        } else if (shown == NETWORK) {
            network_key(key);
        } else if (shown == TASKS) {
            tasks_key(k);
        } else if (shown == CALENDAR) {
            calendar_key(k);
        } else if (shown == THEMES) {
            themes_key(k);
        }
        return true;
    }
    const size_t per = slots_per_column();
    if (k == KEY_CODE_UP && selected % per > 0) {
        select_icon(selected - 1);
    } else if (k == KEY_CODE_DOWN && selected % per + 1 < per && selected + 1 < ICON_COUNT) {
        select_icon(selected + 1);
    } else if (k == KEY_CODE_LEFT && selected >= per) {
        select_icon(selected - per);
    } else if (k == KEY_CODE_RIGHT && selected + per < ICON_COUNT) {
        select_icon(selected + per);
    } else if (key == '\t') {
        select_icon((selected + 1) % ICON_COUNT);
    } else if (key == '\n' || key == '\r' || key == ' ') {
        return open_icon();
    } else if (key == ESC) {
        return false;
    } else if (key == 'w' || key == 'W') {
        update_weather();
    }
    return true;
}

static bool allocate(void)
{
    const struct framebuffer_info *fb = framebuffer_get();
    if (fb == NULL || !fb_console_ready()) {
        return false;
    }
    if (back != NULL && fb->width == width && fb->height == height) {
        return true;
    }
    /* Both buffers in one run of pages, kept for the next time. */
    const uint64_t pages = ((uint64_t)fb->width * fb->height * 4 + 4095) / 4096;
    const uint64_t memory = pmm_alloc_pages(2 * pages);
    if (memory == 0) {
        return false;
    }
    back = pmm_physical_to_virtual(memory);
    wallpaper = pmm_physical_to_virtual(memory + pages * 4096);
    /* Without room for it, every frame is copied whole. */
    const uint64_t shown_memory = pmm_alloc_pages(pages);
    shown_now = shown_memory != 0 ? pmm_physical_to_virtual(shown_memory) : NULL;
    width = fb->width;
    height = fb->height;
    load_theme();
    draw_wallpaper();
    return true;
}

static bool inside(int32_t x, int32_t y, int32_t w, int32_t h)
{
    return pointer_x >= x && pointer_x < x + w && pointer_y >= y && pointer_y < y + h;
}

/* The button under the pointer: '<' takes back the last character. */
static void calc_click(void)
{
    for (size_t i = 0; i < sizeof calc_buttons - 1; i++) {
        int32_t x, y, w, h;
        calc_button_position(i, &x, &y, &w, &h);
        if (inside(x, y, w, h)) {
            calc_key(calc_buttons[i] == '<' ? '\b' : calc_buttons[i]);
        }
    }
}

/* The visible window under the pointer, LEAVE if none. */
static enum action window_at_pointer(void)
{
    for (size_t i = stack_count; i > 0; i--) {
        const struct window *win = &windows[stack[i - 1]];
        if (!win->minimized && inside(win->x, win->y, win->w, win->h)) {
            return stack[i - 1];
        }
    }
    return LEAVE;
}

/* A click on the open windows' buttons in the top bar: brings one up, or
 * puts the topmost away. Whether it was on one. */
static bool click_taskbar(void)
{
    if (pointer_y >= BAR_HEIGHT || pointer_x < TASK_LEFT) {
        return false;
    }
    const size_t i = (size_t)(pointer_x - TASK_LEFT) / TASK_W;
    const enum action kind = nth_window(i);
    if (kind == LEAVE || TASK_LEFT + (int32_t)(i + 1) * TASK_W > taskbar_right) {
        return false;
    }
    if (kind == shown) {
        minimize(kind);
    } else {
        focus(kind);
    }
    return true;
}

/* A click in window `kind`, just brought to the top. What was clicked, for
 * telling a double click on one thing from clicks on two; -1: nothing. */
static int32_t click_window(enum action kind, bool twice, int32_t last_target)
{
    const struct window *win = &windows[kind];
    const int32_t top = win->y + TITLE_H + 10;
    if (pointer_y < win->y + TITLE_H) {
        if (pointer_x >= BUTTON_LEFT(win, 0) - 3) {
            close_window(kind);
        } else if (pointer_x >= BUTTON_LEFT(win, 1) - 3) {
            toggle_maximized(kind);
        } else if (pointer_x >= BUTTON_LEFT(win, 2) - 3) {
            minimize(kind);
        } else if (twice && last_target == 2000 + (int32_t)kind) {
            toggle_maximized(kind);
        } else {
            if (!win->maximized) {
                dragging = MOVE;
                grab_x = pointer_x - win->x;
                grab_y = pointer_y - win->y;
            }
            return 2000 + (int32_t)kind;
        }
        return -1;
    }
    if (!win->maximized && inside(win->x + win->w - 18, win->y + win->h - 18, 18, 18)) {
        dragging = RESIZE;
        grab_x = win->x + win->w - pointer_x;
        grab_y = win->y + win->h - pointer_y;
        return -1;
    }
    if (pointer_y < top) {
        return -1;
    }
    const size_t row = (size_t)((pointer_y - top) / ROW_H);
    if (kind == FILES && row < visible_rows(FILES) && entry_top + row < entry_count) {
        const int32_t target = 3000 + (int32_t)(entry_top + row);
        entry_selected = entry_top + row;
        files_status();
        if (twice && target == last_target) {
            files_key('\n');
            return -1;
        }
        return target;
    }
    if (kind == TASKS && row >= 1 && row < visible_rows(TASKS) && row - 1 < task_count) {
        task_selected = tasks[row - 1].id;
    } else if (kind == THEMES && (size_t)((pointer_y - top) / THEME_ROW) < THEME_COUNT) {
        choose_theme((size_t)((pointer_y - top) / THEME_ROW));
    } else if (kind == CALCULATOR) {
        calc_click();
    } else if (kind == CALENDAR) { /* the left half: a month back; the right: on */
        calendar_key(pointer_x < win->x + win->w / 2 ? KEY_CODE_LEFT : KEY_CODE_RIGHT);
    }
    return -1;
}

/* A left click where the pointer is; `twice` if it was the second of a
 * double click. False to leave the desktop. Clicking selects; a double
 * click on the same thing opens it. */
static bool click(bool twice)
{
    static int32_t last_target = -1;
    if (confirming != NOTHING) {
        show_status(); /* a click is no yes */
    }
    if (click_taskbar()) {
        last_target = -1;
        return true;
    }
    const enum action kind = window_at_pointer();
    if (kind != shown) {
        focus(kind);
    }
    if (kind != LEAVE) {
        last_target = click_window(kind, twice, last_target);
        return true;
    }
    if (on_weather_widget(pointer_x, pointer_y)) {
        last_target = -1;
        update_weather();
        return true;
    }
    if (on_clock_widget(pointer_x, pointer_y)) {
        last_target = -1;
        open_window(CALENDAR);
        return true;
    }
    for (size_t i = 0; i < ICON_COUNT; i++) {
        int32_t x, y;
        slot_position(i, &x, &y);
        if (inside(x + 2, y - 6, SLOT_W - 4, SLOT_H - 6)) {
            const bool open = twice && (int32_t)i == last_target;
            select_icon(i);
            last_target = open ? -1 : (int32_t)i;
            return open ? open_icon() : true;
        }
    }
    last_target = -1;
    return true;
}

bool desktop_run(const struct desktop_host *desktop_host)
{
    if (!allocate() || !screen_take()) {
        return false;
    }
    host = desktop_host;
    for (enum action kind = LEAVE; kind < RUN; kind++) {
        windows[kind].open = false;
    }
    stack_count = 0;
    shown = LEAVE;
    dragging = NO_DRAG;
    confirming = NOTHING;
    shown_valid = false; /* the console is on the screen */
    select_icon(selected);
    console_write("[desktop] ");
    char count[8];
    format_dec_u64(count, sizeof count, ICON_COUNT);
    console_write(count);
    console_write(" icons: arrows move, Enter opens, Esc goes back to the shell\n");
    have_mouse = mouse_init();
    if (have_mouse) {
        console_write("[desktop] mouse: click selects, double-click opens\n");
        mouse_take_wheel(); /* anything from before */
        if (pointer_x == 0 && pointer_y == 0) {
            pointer_x = (int32_t)width / 2;
            pointer_y = (int32_t)height / 2;
        }
        struct mouse_state m;
        mouse_take(&m); /* anything from before */
        seen_x = m.x;
        seen_y = m.y;
    }
    char clock[48] = "", now[48];
    uint64_t next_refresh = pit_ticks() + REFRESH_TICKS;
    const uint64_t second = 1000000000ull / pit_tick_length_ns();
    uint64_t next_sample = 0;
    battery_read(&battery);
    for (bool changed = true;;) {
        if (pit_ticks() >= next_sample) {
            next_sample = pit_ticks() + second;
            sample();
            changed = changed || visible(MONITOR) || visible(TASKS);
        }
        if (changed) {
            host->clock(clock, sizeof clock);
            redraw();
            changed = false;
        }
        if (shown == LEAVE && pit_ticks() >= weather_next && network_up()) {
            update_weather(); /* by itself: on opening, then every half hour */
            changed = true;
            continue;
        }
        wait_prepare(&input_wait); /* before the checks: kernel/sched/waitq.h */
        char key;
        if (host->poll_key(&key)) {
            if (!handle_key(key)) {
                break;
            }
            changed = true;
            continue;
        }
        if (have_mouse) {
            struct mouse_state m;
            mouse_take(&m);
            /* Where the host's pointer is, when the machine says (the
             * vmmouse); otherwise how far the mouse moved. */
            if (m.absolute && (m.x != seen_x || m.y != seen_y)) {
                seen_x = m.x;
                seen_y = m.y;
                m.dx = (int32_t)((uint64_t)m.x * width / 65536u) - pointer_x;
                m.dy = (int32_t)((uint64_t)m.y * height / 65536u) - pointer_y;
            }
            if (m.dx != 0 || m.dy != 0) {
                move_pointer(m.dx, m.dy);
                if (dragging != NO_DRAG) {
                    drag();
                    changed = true;
                }
            }
            const int32_t notches = mouse_take_wheel();
            if (notches != 0 && shown == FILES && entry_count != 0) {
                entry_selected = (size_t)clamp((int32_t)entry_selected + 3 * notches, 0,
                                               (int32_t)entry_count - 1);
                keep_in_view();
                files_status();
                changed = true;
            }
            if (m.left_clicks != 0) {
                /* Both presses of a double click may come at once. */
                if ((m.left_clicks >= 2 && !click(false)) || !click(m.double_click)) {
                    break;
                }
                changed = true;
            }
            if (!(m.buttons & MOUSE_LEFT)) {
                dragging = NO_DRAG;
            }
            if (changed || m.dx != 0 || m.dy != 0) {
                continue;
            }
        }
        const uint64_t ticks = pit_ticks();
        if (ticks < next_refresh) {
            const uint64_t idle = host->idle_ticks();
            wait_sleep(idle < next_refresh - ticks ? idle : next_refresh - ticks);
            continue;
        }
        next_refresh = ticks + REFRESH_TICKS;
        { /* the clock, now and then */
            host->clock(now, sizeof now);
            changed = strcmp(now, clock) != 0;
            if (visible(NETWORK)) { /* live: answer the network, and count it */
                net_poll();
                const size_t length = network_page.length;
                const uint64_t sum = network_checksum();
                fill_network();
                changed = changed || length != network_page.length || sum != network_checksum();
            }
            const struct battery_state before = battery;
            battery_read(&battery);
            changed = changed || before.present != battery.present ||
                      before.percent != battery.percent || before.charging != battery.charging;
        }
    }
    wait_finish(&input_wait);
    screen_give(sched_current_id());
    console_write("[desktop] back to the shell\n");
    return true;
}
