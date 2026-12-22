/*
 * kernel/desktop.c - The graphical desktop. See desktop.h.
 *
 * Everything is drawn into a back buffer in RAM (0x00RRGGBB pixels) and
 * copied to the framebuffer, so nothing flickers. The wallpaper is drawn
 * once into a buffer of its own; each frame starts from a copy of it.
 * A third buffer holds what the screen shows, so that a frame writes to
 * the framebuffer (slow memory) only the part of each row that changed.
 *
 * Text uses the console's 5x7 font at twice its size in 12x18 cells, the
 * same as the console, so the boot test can read the bars.
 */
#include "kernel/desktop.h"

#include "arch/x86_64/cpu.h"
#include "drivers/input/mouse.h"
#include "drivers/timer/pit.h"
#include "drivers/video/fb_console.h"
#include "drivers/video/font.h"
#include "drivers/video/framebuffer.h"
#include "kernel/battery.h"
#include "kernel/console.h"
#include "kernel/net.h"
#include "kernel/tcp.h"
#include "kernel/vfs.h"
#include "kernel/waitq.h"
#include "lib/calendar.h"
#include "lib/dns.h"
#include "lib/format.h"
#include "lib/http.h"
#include "lib/key_codes.h"
#include "lib/string.h"
#include "lib/weather.h"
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
#define FILES_MAX   192
#define NAME_MAX    64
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

enum action { LEAVE, FILES, SYSTEM, NETWORK, RUN };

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
    {"Calendar", ICON_CALENDAR, "Calendar - this month", RUN, "cal", true},
    {"Starfall", ICON_STARFALL, "Starfall - catch the stars, dodge the rocks", RUN, "starfall",
     false},
    {"Worm", ICON_WORM, "Worm - steer the worm to the food", RUN, "worm", false},
    {"Life", ICON_LIFE, "Life - Conway's Game of Life", RUN, "life", false},
    {"Notes", ICON_NOTES, "Notes - the notes in /home/notes.txt", RUN, "note", true},
    {"Tasks", ICON_TASKS, "Tasks - threads and their CPU use, live (Q quits)", RUN, "top", false},
    {"About", ICON_ABOUT, "About - this system at a glance", RUN, "neofetch", true},
    {"Restart", ICON_RESTART, "Restart - restart the computer", RUN, "reboot", false},
    {"Shut down", ICON_POWER, "Shut down - turn the computer off", RUN, "shutdown", false},
};
#define ICON_COUNT (sizeof icons / sizeof icons[0])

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

/* A rectangle with rounded corners of `radius`, blended in at `alpha`
 * (255: solid). */
static void round_rect(int32_t x, int32_t y, int32_t w, int32_t h, int32_t radius, uint32_t color,
                       uint32_t alpha)
{
    for (int32_t py = 0; py < h; py++) {
        const int32_t sy = y + py;
        if (sy < 0 || sy >= (int32_t)height) {
            continue;
        }
        for (int32_t px = 0; px < w; px++) {
            const int32_t sx = x + px;
            if (sx < 0 || sx >= (int32_t)width) {
                continue;
            }
            /* Outside a corner's quarter circle? */
            const int32_t cx =
                px < radius ? radius - px : (px >= w - radius ? px - (w - radius - 1) : 0);
            const int32_t cy =
                py < radius ? radius - py : (py >= h - radius ? py - (h - radius - 1) : 0);
            if (cx * cx + cy * cy > radius * radius) {
                continue;
            }
            uint32_t *p = back + (size_t)sy * width + sx;
            *p = alpha >= 255 ? color : mix(*p, color, alpha);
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

static int32_t sine(uint32_t phase) /* a full turn is 64; -127..127 */
{
    return SINE[phase & 63];
}

static uint32_t lerp(uint32_t a, uint32_t b, uint32_t t, uint32_t range)
{
    return mix(a, b, t * 255 / (range == 0 ? 1 : range));
}

static void draw_wallpaper(void)
{
    const int32_t h = (int32_t)height;
    for (uint32_t x = 0; x < width; x++) {
        /* Two curtains of light, and the line of the hills. */
        const int32_t green = h * 30 / 100 + sine(x * 64 / 760) * h / 16 / 127 +
                              sine(x * 64 / 230 + 9) * h / 50 / 127;
        const int32_t violet = h * 44 / 100 + sine(x * 64 / 520 + 20) * h / 22 / 127;
        const int32_t hills = h * 84 / 100 + sine(x * 64 / 610 + 5) * h / 28 / 127 +
                              sine(x * 64 / 170 + 30) * h / 90 / 127;
        const int32_t tall = h / 6; /* how far the light reaches up */
        for (int32_t y = 0; y < h; y++) {
            uint32_t c = lerp(0x080b20, 0x2a1748, (uint32_t)y, (uint32_t)h);
            /* Stars, scattered by a hash of the position. */
            const uint32_t hash = (x * 73856093u) ^ ((uint32_t)y * 19349663u);
            if (y < hills && hash % 997u == 0) {
                c = mix(c, 0xffffff, 120 + hash % 135u);
            }
            if (y <= green && y > green - tall) {
                c = mix(c, y > green - 6 ? 0x9cffd0 : 0x34e6a0,
                        (uint32_t)(150 * (tall - (green - y)) / tall));
            } else if (y > green && y < green + 10) {
                c = mix(c, 0x34e6a0, (uint32_t)(150 * (10 - (y - green)) / 10));
            }
            if (y <= violet && y > violet - tall / 2) {
                c = mix(c, 0xb45cff, (uint32_t)(90 * (tall / 2 - (violet - y)) / (tall / 2)));
            }
            if (y >= hills) {
                c = lerp(0x0b0e1e, 0x05060e, (uint32_t)(y - hills), (uint32_t)(h - hills + 1));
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
static enum action shown; /* LEAVE: no window */
static char status[128];

struct entry {
    char name[NAME_MAX];
    bool directory;
    uint64_t size;
};
static struct entry entries[FILES_MAX];
static size_t entry_count, entry_selected, entry_top;
static char files_path[PATH_MAX] = "/";

static char text[TEXT_MAX]; /* the System and Network windows' lines */
static size_t text_length;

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

/* The window's frame: x, y, w, h. */
static void window_rect(int32_t *x, int32_t *y, int32_t *w, int32_t *h)
{
    *w = (int32_t)width - 400 < 760 ? (int32_t)width - 400 : 760;
    if (*w < 360) {
        *w = (int32_t)width - 40;
    }
    *h = (int32_t)height - 2 * BAR_HEIGHT - 80;
    if (*h > 520) {
        *h = 520;
    }
    *x = (int32_t)width - *w - 60 > 300 ? 300 + ((int32_t)width - 300 - *w) / 2
                                        : ((int32_t)width - *w) / 2;
    *y = BAR_HEIGHT + ((int32_t)height - 2 * BAR_HEIGHT - *h) / 2;
}

static size_t visible_rows(void)
{
    int32_t x, y, w, h;
    window_rect(&x, &y, &w, &h);
    return (size_t)((h - 40 - 12) / ROW_H);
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

static void draw_bars(void)
{
    /* Top: the name, and the clock at the right. */
    fill(0, 0, (int32_t)width, BAR_HEIGHT, 0x0d1020);
    fill(0, BAR_HEIGHT - 2, (int32_t)width, 2, 0x34e6a0);
    const int32_t text_top = (BAR_HEIGHT - CELL_H) / 2;
    const int32_t name = draw_text(12, text_top, "AUREON OS", 0x7ff0c0, 20);
    draw_text(12 + name + CELL_W, text_top, "desktop", 0x8088a8, 20);
    char clock[48] = "";
    host->clock(clock, sizeof clock);
    const int32_t clock_left = (int32_t)width - 12 - text_width(clock);
    draw_text(clock_left, text_top, clock, 0xe8ecf4, 40);
    const int32_t battery_left =
        draw_battery(clock_left - (clock[0] != '\0' ? 2 * CELL_W : 0), text_top);
    draw_network(battery_left - 2 * CELL_W, text_top);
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
            round_rect(x + 2, y - 6, SLOT_W - 4, 2, 1, 0x7ff0c0, 200);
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
    round_rect(x, y, WIDGET_W, 2, 1, 0x7ff0c0, 200);
    draw_text(x + 16, y + 10, title, 0x8088a8, 24);
}

/* "2026-12-18 20:30:46" from the host: the time big, the date under it. */
static void draw_clock_widget(int32_t x, int32_t y, const char *clock)
{
    widget_panel(x, y, CLOCK_H, "Time  -  click: calendar");
    if (strlen(clock) < 19) {
        draw_text(x + 16, y + 52, "the clock is not set", 0xe8ecf4, 24);
        return;
    }
    const int32_t advance = (FONT_GLYPH_WIDTH + 1) * CLOCK_SCALE;
    const int32_t time_x = x + (WIDGET_W - 8 * advance + CLOCK_SCALE) / 2;
    for (int32_t i = 0; i < 8; i++) {
        draw_char_scaled(time_x + i * advance, y + 26, clock[11 + i], 0xf2f4f8, CLOCK_SCALE);
    }
    const int year =
        (clock[0] - '0') * 1000 + (clock[1] - '0') * 100 + (clock[2] - '0') * 10 + (clock[3] - '0');
    const int month = (clock[5] - '0') * 10 + (clock[6] - '0');
    const int day = (clock[8] - '0') * 10 + (clock[9] - '0');
    static const char *const days[] = {"Sunday",   "Monday", "Tuesday", "Wednesday",
                                       "Thursday", "Friday", "Saturday"};
    char date[48];
    size_t n = 0;
    const char *parts[] = {days[calendar_weekday(year, month, day)],
                           ", ",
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
    draw_text(x + (WIDGET_W - text_width(date)) / 2, y + 90, date, 0x7ff0c0, 26);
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

static void draw_window_frame(const char *title, int32_t *body_x, int32_t *body_y, int32_t *body_w)
{
    int32_t x, y, w, h;
    window_rect(&x, &y, &w, &h);
    round_rect(x + 8, y + 10, w, h, 10, 0x000000, 110); /* shadow */
    round_rect(x - 1, y - 1, w + 2, h + 2, 10, 0x4a5478, 255);
    round_rect(x, y, w, h, 9, 0x161a2a, 255);
    for (int32_t i = 0; i < 34; i++) { /* the title bar, shaded */
        fill(x + (i < 3 ? 3 - i : 0), y + i, w - 2 * (i < 3 ? 3 - i : 0), 1,
             lerp(0x2c3458, 0x1e2440, (uint32_t)i, 34));
    }
    fill(x, y + 34, w, 1, 0x34e6a0);
    draw_text(x + 14, y + 8, title, 0xf2f4f8, (size_t)(w - 70) / CELL_W);
    round_rect(x + w - 30, y + 8, 18, 18, 5, 0xe84a4a, 255); /* close */
    draw_char(x + w - 27, y + 8, 'x', 0xffffff);
    *body_x = x + 14;
    *body_y = y + 34 + 10;
    *body_w = w - 28;
}

static void draw_files(void)
{
    char title[PATH_MAX + 16] = "Files - ";
    memcpy(title + 8, files_path, strlen(files_path) + 1);
    int32_t x, y, w;
    draw_window_frame(title, &x, &y, &w);
    const size_t rows = visible_rows();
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

static void draw_text_window(const char *title)
{
    int32_t x, y, w;
    draw_window_frame(title, &x, &y, &w);
    const size_t rows = visible_rows();
    const char *line = text;
    for (size_t r = 0; r < rows && line < text + text_length; r++) {
        /* The part before the first ':' is a label. */
        const char *colon = line;
        while (*colon != '\0' && *colon != '\n' && *colon != ':') {
            colon++;
        }
        const uint32_t color = r == 0 ? 0x7ff0c0 : 0xe8ecf4;
        if (*colon == ':' && r != 0) {
            const size_t label = (size_t)(colon - line) + 1;
            draw_text(x, y + (int32_t)r * ROW_H, line, 0x8cc4ff, label);
            draw_text(x + (int32_t)label * CELL_W, y + (int32_t)r * ROW_H, colon + 1, color,
                      (size_t)w / CELL_W - label);
        } else {
            draw_text(x, y + (int32_t)r * ROW_H, line, color, (size_t)w / CELL_W);
        }
        while (line < text + text_length && *line != '\n') {
            line++;
        }
        line++;
    }
}

static void redraw(void)
{
    memcpy(back, wallpaper, (size_t)width * height * sizeof *back);
    draw_icons();
    char clock[48] = "";
    host->clock(clock, sizeof clock);
    draw_widgets(clock);
    if (shown == FILES) {
        draw_files();
    } else if (shown == SYSTEM) {
        draw_text_window("System");
    } else if (shown == NETWORK) {
        draw_text_window("Network");
    }
    draw_bars();
    present();
}

/* ---- Windows' contents ------------------------------------------------- */

static uint64_t text_checksum(void)
{
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < text_length; i++) {
        h = (h ^ (uint8_t)text[i]) * 1099511628211ull;
    }
    return h;
}

static void add_text(const char *s)
{
    while (*s != '\0' && text_length + 1 < TEXT_MAX) {
        text[text_length++] = *s++;
    }
    text[text_length] = '\0';
}

static void add_file(const char *path)
{
    void *data;
    size_t size;
    if (vfs_read_all(path, &data, &size) != VFS_OK) {
        return;
    }
    for (size_t i = 0; i < size && text_length + 1 < TEXT_MAX; i++) {
        text[text_length++] = ((const char *)data)[i];
    }
    text[text_length] = '\0';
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
    text_length = 0;
    add_file("/proc/version");
    add_text("\n");
    add_file("/proc/cpuinfo");
    add_file("/proc/meminfo");
    add_text("uptime:    ");
    void *data;
    size_t size;
    if (vfs_read_all("/proc/uptime", &data, &size) == VFS_OK) {
        for (size_t i = 0; i < size && ((char *)data)[i] != '\n' && text_length + 1 < TEXT_MAX;
             i++) {
            text[text_length++] = ((char *)data)[i];
        }
        text[text_length] = '\0';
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
    text_length = 0;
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
    const size_t before = text_length;
    add_file("/proc/tcp");
    if (text_length == before) {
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

static void entry_path(const struct entry *e, char out[PATH_MAX])
{
    size_t n = strlen(files_path);
    memcpy(out, files_path, n);
    if (n > 1 && n + 1 < PATH_MAX) {
        out[n++] = '/';
    }
    for (size_t i = 0; e->name[i] != '\0' && n + 1 < PATH_MAX; i++) {
        out[n++] = e->name[i];
    }
    out[n] = '\0';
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
        wait_prepare(&input_wait); /* before the checks: kernel/waitq.h */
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

static void run_command(const char *command, bool wait)
{
    fb_console_set_hidden(false);
    shown_valid = false; /* the console draws over the desktop */
    console_clear();
    host->run(command);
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
    fb_console_set_hidden(true);
}

static void select_icon(size_t i)
{
    selected = i;
    set_status(icons[i].about, "  -  Enter: open  Esc: terminal");
}

/* Open the selected icon. False to leave the desktop. */
static bool open_icon(void)
{
    const struct icon *icon = &icons[selected];
    switch (icon->action) {
    case LEAVE:
        return false;
    case FILES:
        shown = FILES;
        open_folder(files_path);
        break;
    case SYSTEM:
    case NETWORK:
        shown = icon->action;
        if (icon->action == SYSTEM) {
            fill_system();
        } else {
            fill_network();
        }
        console_write("[desktop] ");
        console_write(icon->label);
        console_putc('\n');
        set_status(icon->label, icon->action == NETWORK ? NETWORK_KEYS : "  -  Esc: close");
        break;
    case RUN:
        console_write("[desktop] running ");
        console_write(icon->command);
        console_putc('\n');
        run_command(icon->command, icon->wait);
        break;
    }
    return true;
}

static void files_key(char key)
{
    const size_t rows = visible_rows();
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
    } else if (key == BACKSPACE || key == DELETE_KEY) {
        folder_up();
        return;
    } else if ((key == '\n' || key == '\r') && entry_count != 0) {
        const struct entry *e = &entries[entry_selected];
        char path[PATH_MAX];
        entry_path(e, path);
        if (e->directory) {
            open_folder(path);
            return;
        }
        /* A program runs; any other file opens in the editor. */
        char command[PATH_MAX + 8];
        const bool program = strcmp(files_path, "/bin") == 0;
        size_t n = 0;
        const char *prefix = program ? "" : "edit \"";
        for (const char *p = prefix; *p != '\0'; p++) {
            command[n++] = *p;
        }
        for (const char *p = program ? e->name : path; *p != '\0' && n + 2 < sizeof command; p++) {
            command[n++] = *p;
        }
        if (!program) {
            command[n++] = '"';
        }
        command[n] = '\0';
        console_write("[desktop] running ");
        console_write(command);
        console_putc('\n');
        run_command(command, program);
        open_folder(files_path); /* it may have changed */
        return;
    }
    if (entry_selected < entry_top) {
        entry_top = entry_selected;
    } else if (entry_selected >= entry_top + rows) {
        entry_top = entry_selected - rows + 1;
    }
    files_status();
}

/* Handle a key. False to leave the desktop. */
static bool handle_key(char key)
{
    const uint8_t k = (uint8_t)key;
    if (shown != LEAVE) {
        if (key == ESC) {
            shown = LEAVE;
            select_icon(selected);
        } else if (shown == FILES) {
            files_key(key);
        } else if (shown == NETWORK) {
            network_key(key);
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
    draw_wallpaper();
    return true;
}

static bool inside(int32_t x, int32_t y, int32_t w, int32_t h)
{
    return pointer_x >= x && pointer_x < x + w && pointer_y >= y && pointer_y < y + h;
}

/* A left click where the pointer is; `twice` if it was the second of a
 * double click. False to leave the desktop. Clicking selects; a double
 * click on the same thing opens it. */
static bool click(bool twice)
{
    static int32_t last_target = -1;
    int32_t target = -1;
    if (shown != LEAVE) {
        int32_t x, y, w, h;
        window_rect(&x, &y, &w, &h);
        if (inside(x + w - 34, y + 4, 26, 26)) { /* the close box */
            shown = LEAVE;
            select_icon(selected);
            last_target = -1;
            return true;
        }
        if (inside(x, y, w, h)) {
            const int32_t top = y + 34 + 10;
            if (shown == FILES && pointer_y >= top) {
                const size_t row = (size_t)((pointer_y - top) / ROW_H);
                const size_t i = entry_top + row;
                if (row < visible_rows() && i < entry_count) {
                    target = 1000 + (int32_t)i;
                    entry_selected = i;
                    files_status();
                    if (twice && target == last_target) {
                        target = -1;
                        files_key('\n');
                    }
                }
            }
            last_target = target;
            return true;
        }
        shown = LEAVE; /* a click outside closes the window */
        select_icon(selected);
    }
    if (on_weather_widget(pointer_x, pointer_y)) {
        last_target = -1;
        update_weather();
        return true;
    }
    if (on_clock_widget(pointer_x, pointer_y)) {
        last_target = -1;
        run_command("cal", true); /* this month */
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
    if (!allocate()) {
        return false;
    }
    host = desktop_host;
    shown = LEAVE;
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
        if (pointer_x == 0 && pointer_y == 0) {
            pointer_x = (int32_t)width / 2;
            pointer_y = (int32_t)height / 2;
        }
        struct mouse_state m;
        mouse_take(&m); /* anything from before */
        seen_x = m.x;
        seen_y = m.y;
    }
    fb_console_set_hidden(true);
    char clock[48] = "", now[48];
    uint64_t next_refresh = pit_ticks() + REFRESH_TICKS;
    battery_read(&battery);
    for (bool changed = true;;) {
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
        wait_prepare(&input_wait); /* before the checks: kernel/waitq.h */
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
            }
            if (m.left_clicks != 0) {
                /* Both presses of a double click may come at once. */
                if ((m.left_clicks >= 2 && !click(false)) || !click(m.double_click)) {
                    break;
                }
                changed = true;
                continue;
            }
            if (m.dx != 0 || m.dy != 0) {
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
            if (shown == NETWORK) { /* live: answer the network, and count it */
                net_poll();
                const size_t length = text_length;
                const uint64_t sum = text_checksum();
                fill_network();
                changed = changed || length != text_length || sum != text_checksum();
            }
            const struct battery_state before = battery;
            battery_read(&battery);
            changed = changed || before.present != battery.present ||
                      before.percent != battery.percent || before.charging != battery.charging;
        }
    }
    wait_finish(&input_wait);
    fb_console_set_hidden(false);
    console_write("[desktop] back to the shell\n");
    return true;
}
