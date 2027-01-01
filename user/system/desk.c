/*
 * user/system/desk.c - Windows in user space.
 *
 *   desk [program]   windows, each with a program: a terminal for one that prints
 *                    (/bin/sh if none is named), or what it draws (window.h)
 *
 * Everything here runs in ring 3: it takes the screen, draws every pixel in
 * memory of its own and hands the kernel the rectangles that changed, and
 * waits in one place for a key, the mouse or the output of a program. The
 * kernel's own desktop (kernel/ui/desktop.c) is what this is to replace.
 *
 * It looks as the kernel's own desktop does. The bar at the top has Start (the
 * system's name, or the key with the logo), which finds programs by name, what is
 * open, the network, the battery and the clock. The panels at the right have the
 * time (a click: the calendar) and the weather, from wttr.in (a click: now). The icons open with a
 * double click, or with the arrows and Enter while no window is in front.
 *
 * Ctrl+T a terminal, Ctrl+F the files, Ctrl+K the calculator, Ctrl+S the
 * settings, Ctrl+N the next window, Ctrl+W closes this one, Ctrl+Q leaves; but
 * a program in front that wants the keys with Ctrl (WINDOW_APP) has them. A
 * title bar moves its window, an edge resizes it; dropped at the screen's edge
 * it takes that half, that quarter, or all of it, as with Super and an arrow.
 * Alt+Tab chooses a window, Alt+F4 closes one, Super+D shows the desktop,
 * Super+E the files, Super+I the settings, Super+A the quick settings with what
 * desk had to say (also a click on the clock), Super+L locks the screen. Other
 * keys go to the program in front. The right button opens a menu. Ctrl+V in a
 * terminal types what was copied. Ctrl+C is a key too; twice while desk hangs, it
 * ends desk.
 *
 * It prints the window in front, when that changes, for the tests: the text is
 * on the console when desk has ended.
 */
#include "aureon.h"
#include "canvas.h"
#include "icons.h"
#include "lib/art/aurora.h"
#include "lib/fs/path.h"
#include "lib/net/weather.h"
#include "lib/text/key_codes.h"
#include "lib/time/calendar.h"
#include "window.h"

#define CELL_W      9 /* a terminal's character */
#define CELL_H      18
#define COLUMNS     82 /* of a new window */
#define ROWS        22
#define COLUMNS_MAX 214 /* a larger window has an empty edge */
#define ROWS_MAX    56
#define BAR_H       34
#define TITLE_H     34
#define BUTTON_W    18  /* minimize, maximize and close, in the title, */
#define BUTTON_STEP 24  /* and from one to the next */
#define GRIP        5   /* an edge is this wide, to each side, for the mouse */
#define SMALL_W     330 /* no window is smaller */
#define SMALL_H     180
#define EDGE        1
#define PADDING     3 /* left of a window's text */
#define RADIUS      9
#define SHADOW      28 /* how far a window's reaches, */
#define SHADOW_Y    8  /* and how much lower it is */
#define WINDOW_W    (WINDOW_WIDTH + 2 * EDGE)
#define WINDOW_H    (WINDOW_HEIGHT + TITLE_H + EDGE)
_Static_assert(WINDOW_WIDTH == COLUMNS * CELL_W + 2 * PADDING && WINDOW_HEIGHT == ROWS * CELL_H,
               "a window's text fills it, as a program's picture does");
#define WINDOWS_MAX 6 /* each takes 2 of the 16 descriptors, and 2 more to start; and memory */
#define POINTER_W   15
#define POINTER_H   17

#define COLOR_WHITE   0xffffffu
#define TERMINAL_TEXT 0xd0d0d0u /* a terminal is dark on every desktop */
#define TERMINAL_BODY 0x0c0c0cu

/* The colors of all but what is in the windows. `link` is the theme's. */
static struct {
    unsigned int bar, border, button, text, dim, link, link_text;
    unsigned int menu, hover; /* Start; what the pointer is on */
    int shadow;
} colors = {0x0d1020, 0x363e58, 0x3a4670, 0xe8ecf4, 0x8088a8, 0, 0, 0x161a2a, 0x2a3358, 130};
static int dark;           /* inside windows */
static int wallpaper_kind; /* which of aurora_themes */

static const struct text_style interface = {&font_ui, 14 * 64};
static const struct text_style fixed = {&font_mono, 983}; /* CELL_W by CELL_H */

/* Where a window is: by itself, or at an edge of the screen. */
enum place {
    FREE,
    MAXIMIZED,
    LEFT_HALF,
    RIGHT_HALF,
    TOP_LEFT,
    TOP_RIGHT,
    LOW_LEFT,
    LOW_RIGHT,
    HIDDEN, /* only what a key asks for: minimized */
};

struct window {
    int open;
    int x, y, w, h; /* with its title and edges */
    enum place place;
    struct rectangle normal; /* where it was before it was put at an edge */
    int minimized;           /* these are the lowest of the stack */
    int columns, rows;       /* of its text */
    long id, to, from;       /* a terminal's program, and the ends of its pipes */
    int number;
    int hold;                     /* a program, not a shell: its window stays when it ends, */
    int ended;                    /* until a key */
    struct window_memory *memory; /* shared with the program, which writes what it
                                   * likes to it, at any time; NULL: none */
    int picture;                  /* what it draws there is shown, not its text */
    unsigned int inputs;          /* put there so far */
    char name[32];
    char title[64];           /* as the program asked; empty: its name and number */
    int close_asked;          /* it was told WINDOW_CLOSE, */
    unsigned int close_input; /* by this input */
    int column, row;
    unsigned int color;
    int escape; /* 0; 1: after ESC; 2: in ESC [ */
    int numbers[4], count;
    char text[ROWS_MAX][COLUMNS_MAX];
    unsigned int colors[ROWS_MAX][COLUMNS_MAX];
};

static struct window windows[WINDOWS_MAX];
static struct window *stack[WINDOWS_MAX]; /* the open ones, the front one last */
static int open_count, terminals_made;
static unsigned int *frame;     /* the whole screen, but the pointer */
static unsigned int *wallpaper; /* as large; NULL: no memory for it */
static int width, height;
static struct rectangle damage; /* what of it is out of date */
static struct canvas canvas;    /* the frame, and what of it is being drawn */
static int pointer_x, pointer_y;
static const char *program = "/bin/sh";

/* The window that has the keys; NULL: none, or all are minimized. */
static struct window *front(void)
{
    return open_count > 0 && !stack[open_count - 1]->minimized ? stack[open_count - 1] : NULL;
}

/* ---- Drawing --------------------------------------------------------------- */

static int least(int a, int b)
{
    return a < b ? a : b;
}

static int most(int a, int b)
{
    return a > b ? a : b;
}

/* The rectangle has to be drawn again. */
static void changed(int x, int y, int w, int h)
{
    const struct rectangle screen = {0, 0, width, height};
    const struct rectangle r = canvas_common((struct rectangle){x, y, w, h}, screen);
    if (r.w == 0 || damage.w == 0) {
        damage = r.w == 0 ? damage : r;
        return;
    }
    const int left = least(r.x, damage.x), top = least(r.y, damage.y);
    damage.w = most(r.x + r.w, damage.x + damage.w) - left;
    damage.h = most(r.y + r.h, damage.y + damage.h) - top;
    damage.x = left;
    damage.y = top;
}

static void show(struct rectangle r)
{
    const struct picture p = {frame + (long)r.y * width + r.x,
                              (unsigned long)width,
                              (unsigned long)r.x,
                              (unsigned long)r.y,
                              (unsigned long)r.w,
                              (unsigned long)r.h};
    draw(&p);
}

/* What the pointer looks like: an arrow, or what a drag from here resizes. */
enum { SIDE_LEFT = 1, SIDE_RIGHT = 2, SIDE_TOP = 4, SIDE_LOW = 8 };
static int pointer_sides;

/* Where its picture starts: an arrow points with its corner, the others with
 * their middle. */
static struct rectangle pointer_place(void)
{
    const int off = pointer_sides != 0 ? POINTER_W / 2 : 0;
    const struct rectangle screen = {0, 0, width, height};
    return canvas_common((struct rectangle){pointer_x - off, pointer_y - off, POINTER_W, POINTER_H},
                         screen);
}

/* Whether an arrow with two heads, along what `sides` resizes, covers the spot. */
static int on_double_arrow(int sides, int x, int y)
{
    const int across = (sides & (SIDE_LEFT | SIDE_RIGHT)) != 0;
    const int down = (sides & (SIDE_TOP | SIDE_LOW)) != 0;
    const int falls = sides == (SIDE_LEFT | SIDE_TOP) || sides == (SIDE_RIGHT | SIDE_LOW);
    const int other = falls ? y : -y;
    /* Along the arrow and off it. On a slope a step is two. */
    const int along = across && down ? x + other : across ? x : y;
    const int off = across && down ? x - other : across ? y : x;
    const int a = along < 0 ? -along : along, b = off < 0 ? -off : off;
    const int length = across && down ? 9 : 6;
    return (b <= (across && down) && a <= length) || (a >= length - 3 && a + b <= length);
}

static void show_pointer(void)
{
    static const char *const shape[POINTER_H] = {
        /* the arrow */
        "k...........", "kk..........", "kwk.........", "kwwk........", "kwwwk.......",
        "kwwwwk......", "kwwwwwk.....", "kwwwwwwk....", "kwwwwwwwk...", "kwwwwwwwwk..",
        "kwwwwwkkkkk.", "kwwkwwk.....", "kwk.kwwk....", "kk..kwwk....", "k....kwwk...",
        ".....kwwk...", "......kk....",
    };
    static unsigned int image[POINTER_H][POINTER_W];
    const struct rectangle r = pointer_place();
    const int off = pointer_sides != 0 ? POINTER_W / 2 : 0;
    if (r.w == 0) {
        return;
    }
    for (int row = 0; row < r.h; row++) {
        for (int column = 0; column < r.w; column++) {
            const int x = r.x + column - pointer_x, y = r.y + row - pointer_y;
            char c = '.';
            if (off == 0) {
                c = x < 12 ? shape[y][x] : '.';
            } else if (on_double_arrow(pointer_sides, x, y)) {
                c = 'w';
            } else {
                for (int i = 0; i < 9; i++) { /* a dark edge around it */
                    c = on_double_arrow(pointer_sides, x + i % 3 - 1, y + i / 3 - 1) ? 'k' : c;
                }
            }
            image[row][column] = c == 'k'   ? 0x101010u
                                 : c == 'w' ? COLOR_WHITE
                                            : frame[(long)(r.y + row) * width + r.x + column];
        }
    }
    const struct picture p = {&image[0][0],       POINTER_W,          (unsigned long)r.x,
                              (unsigned long)r.y, (unsigned long)r.w, (unsigned long)r.h};
    draw(&p);
}

static void move_pointer(int x, int y, int sides)
{
    if (x == pointer_x && y == pointer_y && sides == pointer_sides) {
        return;
    }
    const struct rectangle before = pointer_place();
    if (before.w > 0) {
        show(before);
    }
    pointer_x = x;
    pointer_y = y;
    pointer_sides = sides;
    show_pointer();
}

/* ---- What there is to see ---------------------------------------------------- */

static const struct text_style bold = {&font_ui_bold, 14 * 64};
static const struct text_style small = {&font_ui, 12 * 64};

static size_t add(char *out, size_t n, size_t size, const char *text)
{
    while (*text != '\0' && n + 1 < size) {
        out[n++] = *text++;
    }
    out[n] = '\0';
    return n;
}

static void title_of(const struct window *w, char *out, size_t size)
{
    const char digit[2] = {(char)('0' + w->number % 10), '\0'};
    if (w->title[0] != '\0') {
        copy_string(out, w->title, size);
        return;
    }
    size_t n = add(out, 0, size, w->name);
    n = add(out, n, size, " ");
    n = add(out, n, size, digit);
    add(out, n, size, w->ended ? " ended - any key closes it" : "");
}

/* Where the inside of a window is, under its title. */
static struct rectangle inside_of(const struct window *w)
{
    const int edge = w->place == MAXIMIZED ? 0 : EDGE;
    return (struct rectangle){w->x + edge, w->y + TITLE_H, w->w - 2 * edge, w->h - TITLE_H - edge};
}

static void draw_inside(const struct window *w, int front)
{
    const struct rectangle in = inside_of(w);
    const int left = in.x, top = in.y;
    canvas_fill(&canvas, left, top, in.w, in.h, TERMINAL_BODY);
    if (w->picture) {
        const struct rectangle seen = {left, top, least(in.w, WINDOW_WIDTH_MAX),
                                       least(in.h, WINDOW_HEIGHT_MAX)};
        const struct rectangle r = canvas_common(seen, canvas.clip);
        for (int y = r.y; y < r.y + r.h; y++) {
            for (int x = r.x; x < r.x + r.w; x++) {
                frame[(long)y * width + x] = w->memory->pixels[y - top][x - left];
            }
        }
        return;
    }
    for (int row = 0; row < w->rows; row++) {
        for (int column = 0; column < w->columns; column++) {
            if (w->text[row][column] != ' ') {
                canvas_char(&canvas, fixed, left + PADDING + column * CELL_W, top + row * CELL_H,
                            w->text[row][column], w->colors[row][column]);
            }
        }
    }
    if (front) {
        canvas_fill(&canvas, left + PADDING + w->column * CELL_W,
                    top + w->row * CELL_H + CELL_H - 2, CELL_W, 2, COLOR_WHITE);
    }
}

/* The three buttons of a title; `hovered` when the pointer is on one. */
#define BUTTON_HIDE  200
#define BUTTON_FILL  201
#define BUTTON_CLOSE 202
static int hovered =
    -1; /* what the pointer is on: an item of the bar, a thing of Start, a button */
static const struct window *hovered_window; /* with that button */

static struct rectangle title_button(const struct window *w, int button)
{
    return (struct rectangle){w->x + w->w - 30 - (BUTTON_CLOSE - button) * BUTTON_STEP, w->y + 8,
                              BUTTON_W, BUTTON_W};
}

static void draw_title_buttons(const struct window *w, int front)
{
    for (int button = BUTTON_HIDE; button <= BUTTON_CLOSE; button++) {
        const struct rectangle r = title_button(w, button);
        const int on = hovered == button && hovered_window == w;
        const unsigned int face = button == BUTTON_CLOSE && (front || on) ? 0xe84a4a : 0x4a5478;
        const char *mark = button == BUTTON_CLOSE  ? "x"
                           : button == BUTTON_HIDE ? "-"
                           : w->place == MAXIMIZED ? "o"
                                                   : "+";
        canvas_round(&canvas, r, 5, on ? canvas_mix(face, COLOR_WHITE, 70) : face, 255);
        canvas_pixel_text(&canvas, 2, r.x + 4, r.y, r.w, mark, COLOR_WHITE);
    }
}

static void draw_window(const struct window *w, int front)
{
    const unsigned int edge = front ? 0x5a6690 : colors.border;
    const struct rectangle all = {w->x, w->y, w->w, w->h};
    if (w->place != MAXIMIZED) {
        canvas_shadow(&canvas, (struct rectangle){all.x, all.y + SHADOW_Y, all.w, all.h}, SHADOW,
                      front ? colors.shadow : colors.shadow / 2);
    }
    if (canvas_common(all, canvas.clip).w == 0) {
        return;
    }
    /* What shows past the round corners, put back over them at the end. */
    static unsigned int behind[4][RADIUS][RADIUS];
    const struct rectangle corners[4] = {
        {all.x, all.y, RADIUS, RADIUS},
        {all.x + all.w - RADIUS, all.y, RADIUS, RADIUS},
        {all.x, all.y + all.h - RADIUS, RADIUS, RADIUS},
        {all.x + all.w - RADIUS, all.y + all.h - RADIUS, RADIUS, RADIUS}};
    for (int i = 0; i < 4; i++) {
        const struct rectangle r = canvas_common(corners[i], canvas.clip);
        for (int y = r.y; y < r.y + r.h; y++) {
            for (int x = r.x; x < r.x + r.w; x++) {
                behind[i][y - corners[i].y][x - corners[i].x] = frame[(long)y * width + x];
            }
        }
    }
    canvas_fill(&canvas, all.x, all.y, all.w, all.h, edge);
    const struct rectangle in = inside_of(w);
    for (int row = in.x - all.x; row < TITLE_H - 1; row++) { /* shaded */
        canvas_fill(&canvas, in.x, all.y + row, in.w, 1,
                    front ? canvas_mix(0x36406c, 0x1e2440, row * 255 / TITLE_H) : 0x1a1f34);
    }
    canvas_fill(&canvas, in.x, all.y + TITLE_H - 1, in.w, 1, front ? colors.link : colors.border);
    char title[COLUMNS];
    title_of(w, title, sizeof title);
    canvas_pixel_text(&canvas, 2, all.x + 14, all.y + 8, all.w - 14 - 3 * BUTTON_STEP - 20, title,
                      front ? 0xf2f4f8 : colors.dim);
    draw_title_buttons(w, front);
    draw_inside(w, front);
    if (w->place == MAXIMIZED) {
        return;
    }
    for (int i = 0; i < 4; i++) {
        const struct rectangle r = canvas_common(corners[i], canvas.clip);
        for (int y = r.y; y < r.y + r.h; y++) {
            for (int x = r.x; x < r.x + r.w; x++) {
                const int column = x - corners[i].x, row = y - corners[i].y;
                const int dx = i % 2 == 0 ? column : RADIUS - 1 - column;
                const int dy = i < 2 ? row : RADIUS - 1 - row;
                const int in = canvas_corner(RADIUS, dx, dy);
                const int deep =
                    dx < EDGE || dy < EDGE ? 0 : canvas_corner(RADIUS - EDGE, dx - EDGE, dy - EDGE);
                unsigned int *to = &frame[(long)y * width + x];
                *to = canvas_mix(behind[i][row][column], canvas_mix(edge, *to, deep), in);
            }
        }
    }
}

static void draw_background(void)
{
    const struct rectangle r = canvas.clip;
    if (wallpaper == NULL) {
        canvas_fill(&canvas, r.x, r.y, r.w, r.h, aurora_themes[wallpaper_kind].sky_bottom);
        return;
    }
    for (int y = r.y; y < r.y + r.h; y++) {
        for (int x = r.x; x < r.x + r.w; x++) {
            frame[(long)y * width + x] = wallpaper[(long)y * width + x];
        }
    }
}

/* ---- The bar ------------------------------------------------------------------- */

#define START_W    140 /* the system's name */
#define ITEM_W     46
#define ITEMS_MAX  (1 + WINDOWS_MAX)
#define WIDGET_W   320 /* the panel with the time */
#define WIDGET_H   130
#define WIDGET_GAP 16 /* to the one with the weather, as large */

/* What is on the bar: Start, and the open programs. */
struct item {
    enum icon icon;
    int window; /* in the stack, the highest of its windows; -1: Start */
    char letter;
    int count; /* of its windows */
    int lowest;
    const char *name; /* its program */
};

static int start_open;
static int locked;                        /* only the lock screen is seen */
static char clock_text[2][12] = {"", ""}; /* the time, the date */
static char user_name[16];
static char address[16]; /* empty: no network */
static char battery[24]; /* as /proc/battery has it: "87 charging" or "none" */

/* What Start lists: these first, then what else is in /bin. */
#define APPS_MAX 80
#define PINNED   11
static struct app {
    char label[24], name[24]; /* what it is called; in /bin */
    enum icon icon;
    int single; /* one window is enough */
} apps[APPS_MAX] = {
    {"Files", "files", ICON_FILES, 0},          {"Terminal", "sh", ICON_TERMINAL, 0},
    {"Notepad", "notepad", ICON_NOTEPAD, 0},    {"Calculator", "calculator", ICON_CALCULATOR, 0},
    {"Paint", "paint", ICON_PAINT, 0},          {"Task Manager", "tasks", ICON_TASKS, 1},
    {"Settings", "settings", ICON_SETTINGS, 1}, {"Calendar", "calendar", ICON_CALENDAR, 1},
    {"Writer", "writer", ICON_WRITER, 0},       {"Sheets", "sheets", ICON_SHEETS, 0},
    {"Slides", "slides", ICON_SLIDES, 0}};
static int app_count = PINNED;

static const struct app *app_named(const char *name)
{
    for (int i = 0; i < PINNED; i++) {
        if (strcmp(apps[i].name, name) == 0) {
            return &apps[i];
        }
    }
    return NULL;
}

/* The icons on the desktop, from the top left down. */
static const struct shortcut {
    const char *label, *name; /* in /bin; NULL: what the icon says */
    enum icon icon;
    const char *argument;
} shortcuts[] = {
    {"Terminal", "sh", ICON_TERMINAL, NULL},
    {"Files", "files", ICON_FILES, NULL},
    {"Notepad", "notepad", ICON_NOTEPAD, NULL},
    {"Calculator", "calculator", ICON_CALCULATOR, NULL},
    {"Paint", "paint", ICON_PAINT, NULL},
    {"Calendar", "calendar", ICON_CALENDAR, NULL},
    {"Tasks", "tasks", ICON_TASKS, NULL},
    {"Monitor", "tasks", ICON_MONITOR, "monitor"},
    {"Settings", "settings", ICON_SETTINGS, NULL},
    {"Writer", "writer", ICON_WRITER, NULL},
    {"Sheets", "sheets", ICON_SHEETS, NULL},
    {"Slides", "slides", ICON_SLIDES, NULL},
    {"Starfall", "starfall", ICON_STARFALL, NULL},
    {"Worm", "worm", ICON_WORM, NULL},
    {"Life", "life", ICON_LIFE, NULL},
    {"Restart", NULL, ICON_RESTART, NULL},
    {"Shut down", NULL, ICON_OFF, NULL},
};
#define SHORTCUTS ((int)(sizeof shortcuts / sizeof shortcuts[0]))
#define SLOT_W    120 /* an icon with its label */
#define SLOT_H    104
static int selected; /* one of them */

static int slots_down(void)
{
    return (height - BAR_H - 20) / SLOT_H;
}

static struct rectangle slot_place(int i)
{
    return (struct rectangle){26 + i / slots_down() * SLOT_W,
                              BAR_H + 20 + i % slots_down() * SLOT_H, SLOT_W, SLOT_H};
}

static void shortcuts_changed(void)
{
    changed(0, BAR_H, slot_place(SHORTCUTS - 1).x + SLOT_W, height - BAR_H);
}

static void draw_shortcuts(void)
{
    for (int i = 0; i < SHORTCUTS; i++) {
        const struct rectangle r = slot_place(i);
        const char *label = shortcuts[i].label;
        const int x = r.x + (SLOT_W - 2 * PIXEL_TEXT_W * (int)strlen(label)) / 2;
        if (canvas_common(r, canvas.clip).w == 0) {
            continue;
        }
        if (i == selected && front() == NULL) {
            canvas_round(&canvas, (struct rectangle){r.x + 2, r.y - 6, SLOT_W - 4, SLOT_H - 6}, 10,
                         COLOR_WHITE, 46);
            canvas_round(&canvas, (struct rectangle){r.x + 2, r.y - 6, SLOT_W - 4, 2}, 1,
                         colors.link_text, 200);
        }
        icon_draw(&canvas, shortcuts[i].icon, r.x + (SLOT_W - 48) / 2, r.y + 2, 48, ' ', 0);
        canvas_pixel_text(&canvas, 2, x + 1, r.y + 57, SLOT_W, label, 0x000000);
        canvas_pixel_text(&canvas, 2, x, r.y + 56, SLOT_W, label, 0xf2f4f8);
    }
}

/* The panels at the right: 0 the time in large digits and the date, 1 the weather. */
static struct rectangle widget_place(int i)
{
    return (struct rectangle){width - WIDGET_W - 24, BAR_H + 24 + i * (WIDGET_H + WIDGET_GAP),
                              WIDGET_W, WIDGET_H};
}

static struct weather weather;
static int weather_known;
static char weather_note[40] = "asking wttr.in";

/* The panel; 0 if it is not seen. */
static int draw_panel(struct rectangle r)
{
    if (canvas_common(r, canvas.clip).w == 0) {
        return 0;
    }
    canvas_round(&canvas, r, 12, 0x161a2a, 200);
    canvas_round(&canvas, (struct rectangle){r.x, r.y, r.w, 2}, 1, colors.link_text, 200);
    return 1;
}

static void draw_weather(void)
{
    const struct rectangle r = widget_place(1);
    if (!draw_panel(r)) {
        return;
    }
    if (weather_known) {
        char town[24]; /* "Sofia, Sofia-Capital, BG": the town is enough */
        copy_string(town, weather.place, sizeof town);
        char *comma = strchr(town, ',');
        if (comma != NULL) {
            *comma = '\0';
        }
        canvas_pixel_text(&canvas, 2, r.x + 16, r.y + 14, r.w - 32, town, colors.text);
        canvas_pixel_text(&canvas, 4, r.x + 16, r.y + 44, 150, weather.temperature, 0xf2f4f8);
        canvas_pixel_text(&canvas, 2, r.x + 170, r.y + 44, r.w - 180, weather.conditions,
                          colors.text);
        const int x = canvas_pixel_text(&canvas, 2, r.x + 170, r.y + 66, r.w - 180,
                                        weather.humidity, colors.dim);
        canvas_pixel_text(&canvas, 2, x + 12, r.y + 66, r.x + r.w - x - 20, "humid", colors.dim);
    } else {
        canvas_pixel_text(&canvas, 2, r.x + 16, r.y + 14, r.w - 32, "Weather", colors.text);
    }
    canvas_pixel_text(&canvas, 2, r.x + 16, r.y + 100, r.w - 32, weather_note, colors.dim);
}

/* "Wednesday 30 December 2026", and its length; 0 if the clock is not set. */
static size_t date_text(char *text, size_t size)
{
    static const char *const days[] = {"Sunday",   "Monday", "Tuesday", "Wednesday",
                                       "Thursday", "Friday", "Saturday"};
    char part[3][8];
    if (strlen(clock_text[1]) != 10) {
        return 0;
    }
    copy_string(part[0], clock_text[1], 5); /* 2026-12-30 */
    copy_string(part[1], clock_text[1] + 5, 3);
    copy_string(part[2], clock_text[1] + 8, 3);
    const int year = (int)parse_number(part[0]), month = (int)parse_number(part[1]);
    const int day = (int)parse_number(part[2]);
    if (month < 1 || month > 12 || day < 1 || day > 31) {
        return 0;
    }
    size_t n = add(text, 0, size, days[calendar_weekday(year, month, day)]);
    n = add(text, n, size, " ");
    n = add(text, n, size, part[2]);
    n = add(text, n, size, " ");
    n = add(text, n, size, calendar_month_name(month));
    n = add(text, n, size, " ");
    return add(text, n, size, part[0]);
}

static void draw_clock(void)
{
    const struct rectangle r = widget_place(0);
    if (!draw_panel(r)) {
        return;
    }
    char text[40];
    const size_t n = date_text(text, sizeof text);
    if (n == 0) {
        canvas_pixel_text(&canvas, 2, r.x + 16, r.y + 52, r.w, "the clock is not set", colors.text);
        return;
    }
    canvas_pixel_text(&canvas, 6, r.x + 19, r.y + 14, r.w, clock_text[0], 0xf2f4f8);
    canvas_pixel_text(&canvas, 2, r.x + (r.w - 2 * PIXEL_TEXT_W * (int)n) / 2, r.y + 88, r.w, text,
                      colors.link_text);
}

static enum icon icon_of(const struct window *w)
{
    for (int i = 0; i < SHORTCUTS; i++) {
        if (shortcuts[i].name != NULL && strcmp(shortcuts[i].name, w->name) == 0) {
            return shortcuts[i].icon;
        }
    }
    return ICON_PROGRAM;
}

/* In the order of the windows' places, which does not change. */
static int bar_items(struct item items[ITEMS_MAX])
{
    int count = 1;
    items[0] = (struct item){ICON_FILES, -1, ' ', 0, -1, ""};
    for (int k = 0; k < WINDOWS_MAX; k++) {
        for (int i = 0; i < open_count; i++) {
            if (stack[i] != &windows[k]) {
                continue;
            }
            int at = 1;
            while (at < count && strcmp(items[at].name, stack[i]->name) != 0) {
                at++;
            }
            if (at == count) {
                items[count++] =
                    (struct item){icon_of(stack[i]), i, stack[i]->name[0], 0, i, stack[i]->name};
            }
            items[at].count++;
            items[at].window = most(items[at].window, i);
            items[at].lowest = least(items[at].lowest, i);
        }
    }
    return count;
}

static struct rectangle item_place(int i)
{
    return i == 0 ? (struct rectangle){0, 0, START_W, BAR_H}
                  : (struct rectangle){START_W + (i - 1) * ITEM_W, 0, ITEM_W, BAR_H};
}

/* The bar's item at (x, y); -1: none. */
static int item_at(int x, int y)
{
    struct item items[ITEMS_MAX];
    const int count = bar_items(items);
    const int i = x < START_W ? 0 : 1 + (x - START_W) / ITEM_W;
    return y >= BAR_H || i >= count ? -1 : i;
}

/* Small squares, as `rows` has them. */
static void draw_pattern(int x, int y, const char *const *rows, int count, unsigned int color)
{
    for (int i = 0; i < count; i++) {
        for (int k = 0; rows[i][k] != '\0'; k++) {
            if (rows[i][k] != '.') {
                canvas_fill(&canvas, x + 2 * k, y + 2 * i, 2, 2, color);
            }
        }
    }
}

static int status_left; /* of the bar: from here on it is the network, the battery, the clock */

static int percent_of(const char *text)
{
    int n = 0;
    for (; *text >= '0' && *text <= '9' && n < 100; text++) {
        n = n * 10 + (*text - '0');
    }
    return n;
}

/* The battery's picture and charge, ending at `right`; where it starts. */
static int draw_battery(int right)
{
    static const char *const bolt[] = {"...y", "..yy", ".yy.", "yyyy", ".yy.", "yy..", "y..."};
    static const char *const plug[] = {".w..w.", ".w..w.", "wwwwww", "wwwwww",
                                       ".wwww.", "..ww..", "..ww.."};
    char label[8] = "AC"; /* no battery: a plug */
    const int present = battery[0] >= '0' && battery[0] <= '9';
    const int percent = present ? least(percent_of(battery), 100) : 0;
    if (present) {
        size_t n = 0;
        while (n < 3 && battery[n] >= '0' && battery[n] <= '9') {
            label[n] = battery[n];
            n++;
        }
        label[n] = '%';
        label[n + 1] = '\0';
    }
    int x = right - (int)strlen(label) * 2 * PIXEL_TEXT_W;
    canvas_pixel_text(&canvas, 2, x, 8, 200, label, colors.text);
    if (!present) {
        draw_pattern(x - 18, 9, plug, 7, colors.text);
        return x - 18;
    }
    x -= 39; /* the body, its cap, the charge */
    canvas_fill(&canvas, x, 9, 28, 14, colors.text);
    canvas_fill(&canvas, x + 2, 11, 24, 10, colors.bar);
    canvas_fill(&canvas, x + 28, 13, 3, 6, colors.text);
    const int charging = strchr(battery, 'c') != NULL;
    canvas_fill(&canvas, x + 4, 13, most(20 * percent / 100, 1), 6,
                charging        ? 0x34e6a0
                : percent <= 20 ? 0xe84a4a
                                : 0x8af07a);
    if (charging) {
        draw_pattern(x - 14, 9, bolt, 7, 0xfacc3c);
        return x - 14;
    }
    return x;
}

static void draw_bar(void)
{
    if (canvas_common((struct rectangle){0, 0, width, BAR_H}, canvas.clip).w == 0) {
        return;
    }
    canvas_fill(&canvas, 0, 0, width, BAR_H, colors.bar);
    canvas_fill(&canvas, 0, BAR_H - 2, width, 2, colors.link);
    struct item items[ITEMS_MAX];
    const int count = bar_items(items);
    for (int i = 0; i < count; i++) {
        const struct rectangle r = item_place(i);
        const int in_front = i == 0 ? start_open : !start_open && stack[items[i].window] == front();
        if (i > 0 || in_front || i == hovered) {
            canvas_round(&canvas, (struct rectangle){r.x + 2, 3, r.w - 4, BAR_H - 8}, 5,
                         in_front       ? colors.button
                         : i == hovered ? colors.hover
                                        : 0x1e2440,
                         255);
        }
        if (i == 0) {
            canvas_pixel_text(&canvas, 2, 12, 8, r.w, "AUREON OS", colors.link_text);
            continue;
        }
        icon_draw(&canvas, items[i].icon, r.x + (ITEM_W - 16) / 2, 7, 16, items[i].letter,
                  colors.text);
        if (in_front) {
            canvas_fill(&canvas, r.x + 8, BAR_H - 7, ITEM_W - 16, 2, colors.link);
        }
    }
    /* From the right: the date and the time, and the network. */
    int x = width - 12 - 19 * 2 * PIXEL_TEXT_W;
    canvas_pixel_text(&canvas, 2, x, 8, 200, clock_text[1], colors.text);
    canvas_pixel_text(&canvas, 2, x + 11 * 2 * PIXEL_TEXT_W, 8, 200, clock_text[0], colors.text);
    x = draw_battery(x - 2 * 2 * PIXEL_TEXT_W);
    const char *network = address[0] != '\0' ? address : "offline";
    x -= (2 + (int)strlen(network)) * 2 * PIXEL_TEXT_W;
    canvas_pixel_text(&canvas, 2, x, 8, 200, network,
                      address[0] != '\0' ? colors.text : colors.dim);
    status_left = x - 30;
    for (int i = 0; i < 4; i++) { /* its bars */
        canvas_fill(&canvas, x - 22 + 4 * i, 20 - 4 * i, 2, 3 + 4 * i,
                    address[0] != '\0' ? 0x34e6a0 : colors.dim);
    }
}

/* ---- What desk has to say ---- */

#define NOTES_MAX  5
#define NOTE_W     360
#define NOTE_H     56
#define NOTE_SHOWN 6000ul /* milliseconds */
static struct note {
    char text[64], at[6];
} notes[NOTES_MAX]; /* the newest first */
static int note_count;
static unsigned long note_until; /* the newest is seen by itself; 0: no longer */

static struct rectangle note_place(void)
{
    return (struct rectangle){width - NOTE_W - 20, height - NOTE_H - 20, NOTE_W, NOTE_H};
}

static void note_changed(void)
{
    const struct rectangle r = note_place();
    changed(r.x - SHADOW, r.y - SHADOW, r.w + 2 * SHADOW, r.h + 2 * SHADOW);
}

static void quick_changed(void);

static void notify(const char *a, const char *b)
{
    for (int i = NOTES_MAX - 1; i > 0; i--) {
        notes[i] = notes[i - 1];
    }
    add(notes[0].text, add(notes[0].text, 0, sizeof notes[0].text, a), sizeof notes[0].text, b);
    copy_string(notes[0].at, clock_text[0], sizeof notes[0].at); /* without the seconds */
    note_count = least(note_count + 1, NOTES_MAX);
    note_until = time_ms() + NOTE_SHOWN;
    note_changed();
    quick_changed();
}

/* A box over everything else, with a shadow. */
static void draw_box(struct rectangle r)
{
    canvas_shadow(&canvas, (struct rectangle){r.x, r.y + SHADOW_Y / 2, r.w, r.h}, SHADOW / 2,
                  colors.shadow);
    canvas_round(&canvas, r, RADIUS, colors.border, 255);
    canvas_round(&canvas, (struct rectangle){r.x + 1, r.y + 1, r.w - 2, r.h - 2}, RADIUS - 1,
                 colors.menu, 255);
}

static void draw_note(void)
{
    const struct rectangle r = note_place();
    if (note_until == 0) {
        return;
    }
    draw_box(r);
    canvas_round(&canvas, (struct rectangle){r.x + 10, r.y + 12, 4, r.h - 24}, 2, colors.link, 255);
    canvas_text(&canvas, interface, r.x + 26, r.y + 19, r.w - 40, notes[0].text, colors.text);
}

static void hide_note(void)
{
    if (note_until != 0) {
        note_until = 0;
        note_changed();
    }
}

/* The clock and the network, if they changed. */
static void look_at_system(void)
{
    char text[512];
    const long size = read_file("/proc/date", text, sizeof text - 1);
    text[size > 0 ? size : 0] = '\0';
    char now[2][12] = {"", ""}, at[16] = "";
    if (size >= 19) { /* 2026-12-30 20:15:00 EET */
        copy_string(now[0], text + 11, 9);
        copy_string(now[1], text, 11);
    }
    const long net = read_file("/proc/net", text, sizeof text - 1);
    text[net > 0 ? net : 0] = '\0';
    for (const char *line = text; *line != '\0'; line++) {
        if ((line == text || line[-1] == '\n') && strncmp(line, "address  ", 9) == 0) {
            size_t n = 0;
            for (line += 9;
                 (*line == '.' || (*line >= '0' && *line <= '9')) && n + 1 < sizeof at;) {
                at[n++] = *line++;
            }
            at[n] = '\0';
            break;
        }
    }
    if (strcmp(at, "0.0.0.0") == 0) {
        at[0] = '\0';
    }
    char charge[sizeof battery];
    const long length = read_file("/proc/battery", charge, sizeof charge - 1);
    charge[length > 0 ? length : 0] = '\0';
    if (strcmp(now[0], clock_text[0]) != 0 || strcmp(now[1], clock_text[1]) != 0 ||
        strcmp(at, address) != 0 || strcmp(charge, battery) != 0) {
        static int looked; /* before: a change is news */
        if (looked && strcmp(at, address) != 0) {
            notify(at[0] != '\0' ? "The network is there: " : "The network is gone", at);
        }
        const int low = charge[0] >= '0' && charge[0] <= '9' && percent_of(charge) <= 10 &&
                        strchr(charge, 'c') == NULL;
        static int said_low;
        if (low && !said_low) {
            notify("The battery is nearly empty", "");
        }
        said_low = low;
        looked = 1;
        copy_string(clock_text[0], now[0], sizeof clock_text[0]);
        copy_string(clock_text[1], now[1], sizeof clock_text[1]);
        copy_string(address, at, sizeof address);
        copy_string(battery, charge, sizeof battery);
        const struct rectangle r =
            locked ? (struct rectangle){0, 0, width, height} : widget_place(0);
        changed(width / 2, 0, width - width / 2, BAR_H);
        changed(r.x, r.y, r.w, r.h);
    }
}

/* ---- The weather ---- */

#define WEATHER_AGAIN_MS   1800000ul /* half an hour; */
#define WEATHER_RETRY_MS   15000ul   /* after a failure; twice as long after each one more */
#define WEATHER_RETRY_MOST 300000ul
#define WEATHER_WAIT_MS    20000ul              /* no answer comes after that */
static long weather_from = -1, weather_program; /* the end of its pipe; -1: not asked now */
static unsigned long weather_next, weather_asked;
static char weather_text[256];
static size_t weather_size;

static void weather_says(const char *a, const char *b)
{
    const struct rectangle r = widget_place(1);
    add(weather_note, add(weather_note, 0, sizeof weather_note, a), sizeof weather_note, b);
    changed(r.x, r.y, r.w, r.h);
}

/* Another program fetches it, so that nothing here waits for the network. */
static void ask_weather(void)
{
    static char *const args[] = {"/bin/fetch", "http://wttr.in" WEATHER_PATH, NULL};
    long ends[2];
    if (weather_from >= 0 || pipe(ends) != 0) {
        return;
    }
    const struct spawn_io io = {environ, -1, ends[1]};
    weather_program = spawn_io(args[0], args, &io);
    close(ends[1]);
    weather_asked = time_ms();
    weather_size = 0;
    if (weather_program < 0) {
        close(ends[0]);
        weather_next = weather_asked + WEATHER_RETRY_MOST;
        return;
    }
    weather_from = ends[0];
    weather_says("asking wttr.in", "");
}

static void end_weather(void)
{
    if (weather_from >= 0) {
        kill(weather_program);
        close(weather_from);
        wait_program(weather_program);
        weather_from = -1;
    }
}

/* Every time around: ask when it is time, and take what came. */
static void look_at_weather(void)
{
    if (weather_from < 0) {
        if (address[0] != '\0' && time_ms() >= weather_next) {
            ask_weather();
        }
        return;
    }
    const int late = time_ms() - weather_asked > WEATHER_WAIT_MS;
    long got = 0;
    if (!late) {
        if (ready(1ul << weather_from) <= 0) {
            return;
        }
        got = read(weather_from, weather_text + weather_size, sizeof weather_text - weather_size);
        if (got > 0) {
            weather_size += (size_t)got;
            if (weather_size < sizeof weather_text) {
                return;
            }
        }
    }
    end_weather(); /* that was all, or too much, or too late */
    struct weather now;
    const int known = !late && got <= 0 && weather_parse(weather_text, weather_size, &now);
    static unsigned long retry = WEATHER_RETRY_MS;
    weather_next = time_ms() + (known ? WEATHER_AGAIN_MS : retry);
    retry = known                            ? WEATHER_RETRY_MS
            : retry < WEATHER_RETRY_MOST / 2 ? retry * 2
                                             : WEATHER_RETRY_MOST;
    if (!known) {
        weather_says("no answer from wttr.in", "");
        return;
    }
    weather = now;
    weather_known = 1;
    char at[6];
    copy_string(at, clock_text[0], sizeof at); /* without the seconds */
    weather_says("updated ", at);
}

/* ---- Start ----------------------------------------------------------------------- */

#define MENU_W      560
#define MENU_H      470
#define COLUMNS_IN  5
#define CELL_BOX    100
#define FOUND_MAX   (3 * COLUMNS_IN)
#define THING_POWER 100 /* `hovered`: 20 and on, the programs shown; then these */
#define THING_THEME 101
#define THING_OFF   102 /* what the power button shows: off, restart, leave */

static char searched[24];
static size_t searched_length;
static int found[FOUND_MAX], found_count, chosen; /* in `apps`; in `found` */
static int power_open;

static struct rectangle menu_place(void)
{
    return (struct rectangle){8, BAR_H + 8, MENU_W, MENU_H};
}

static void menu_changed(void)
{
    const struct rectangle m = menu_place();
    changed(m.x - SHADOW, 0, m.w + 2 * SHADOW, m.y + m.h + SHADOW_Y + SHADOW);
}

static char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
}

/* Where in `name` the searched text begins; -1: nowhere. */
static int match_at(const char *name)
{
    for (int at = 0; name[at] != '\0' || searched_length == 0; at++) {
        size_t i = 0;
        while (i < searched_length && lower(name[at + (int)i]) == lower(searched[i])) {
            i++;
        }
        if (i == searched_length) {
            return at;
        }
    }
    return -1;
}

static void find_apps(void)
{
    found_count = chosen = 0;
    const int count = searched_length == 0 ? PINNED : app_count;
    for (int inside = 0; inside < 2; inside++) { /* names that begin with it first */
        for (int i = 0; i < count && found_count < FOUND_MAX; i++) {
            const int at = match_at(apps[i].label);
            if (inside ? at > 0 : at == 0) {
                found[found_count++] = i;
            }
        }
    }
}

static void read_apps(void)
{
    char name[NAME_SIZE];
    const long dir = open("/bin", OPEN_DIRECTORY);
    app_count = PINNED;
    while (dir >= 0 && app_count < APPS_MAX && readdir(dir, name, sizeof name) > 0) {
        /* Not those that are there already, nor desk itself. */
        if (strcmp(name, "desk") != 0 && app_named(name) == NULL &&
            strlen(name) < sizeof apps[0].name) {
            struct app *app = &apps[app_count++];
            copy_string(app->name, name, sizeof app->name);
            copy_string(app->label, name, sizeof app->label);
            app->icon = ICON_PROGRAM;
        }
    }
    if (dir >= 0) {
        close(dir);
    }
}

static void show_start(int open)
{
    if (open == start_open) {
        return;
    }
    start_open = open;
    power_open = 0;
    hovered = hovered >= 20 ? -1 : hovered;
    searched[searched_length = 0] = '\0';
    if (open) {
        read_apps();
        find_apps();
    }
    menu_changed();
}

static struct rectangle app_place(int i)
{
    const struct rectangle m = menu_place();
    return (struct rectangle){m.x + 30 + i % COLUMNS_IN * CELL_BOX,
                              m.y + 104 + i / COLUMNS_IN * CELL_BOX, CELL_BOX, CELL_BOX};
}

static struct rectangle button_place(int thing)
{
    const struct rectangle m = menu_place();
    const int low = m.y + m.h - 48;
    return thing == THING_POWER ? (struct rectangle){m.x + m.w - 64, low, 36, 36}
           : thing == THING_THEME
               ? (struct rectangle){m.x + m.w - 106, low, 36, 36}
               : (struct rectangle){m.x + m.w - 190, low - 130 + 40 * (thing - THING_OFF), 162, 36};
}

static int is_in(struct rectangle r, int x, int y)
{
    return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

/* What of Start is at (x, y); -1: nothing. */
static int thing_at(int x, int y)
{
    for (int thing = THING_OFF; power_open && thing < THING_OFF + 3; thing++) {
        if (is_in(button_place(thing), x, y)) {
            return thing;
        }
    }
    for (int thing = THING_POWER; thing <= THING_THEME; thing++) {
        if (is_in(button_place(thing), x, y)) {
            return thing;
        }
    }
    for (int i = 0; i < found_count; i++) {
        if (is_in(app_place(i), x, y)) {
            return 20 + i;
        }
    }
    return -1;
}

static void draw_start(void)
{
    if (!start_open) {
        return;
    }
    const struct rectangle m = menu_place();
    canvas_shadow(&canvas, (struct rectangle){m.x, m.y + SHADOW_Y, m.w, m.h}, SHADOW,
                  colors.shadow);
    canvas_round(&canvas, m, RADIUS, colors.border, 255);
    canvas_round(&canvas, (struct rectangle){m.x + 1, m.y + 1, m.w - 2, m.h - 2}, RADIUS - 1,
                 colors.menu, 255);
    /* The search box, with a line below it as it has the keys. */
    const struct rectangle box = {m.x + 30, m.y + 24, m.w - 60, 34};
    canvas_round(&canvas, box, 5, colors.link, 255);
    canvas_round(&canvas, (struct rectangle){box.x, box.y, box.w, box.h - 2}, 5, colors.button,
                 255);
    icon_draw(&canvas, ICON_SEARCH, box.x + 10, box.y + 8, 17, ' ', colors.dim);
    const int end = canvas_text(&canvas, interface, box.x + 38, box.y + 8, box.w - 50,
                                searched_length == 0 ? "Type to search" : searched,
                                searched_length == 0 ? colors.dim : colors.text);
    canvas_fill(&canvas, searched_length == 0 ? box.x + 36 : end + 1, box.y + 8, 1, 18,
                colors.text);
    canvas_text(&canvas, bold, m.x + 36, m.y + 76, 300,
                searched_length == 0 ? "Programs"
                : found_count == 0   ? "Nothing found"
                                     : "Found",
                colors.text);
    for (int i = 0; i < found_count; i++) {
        const struct rectangle r = app_place(i);
        const struct app *app = &apps[found[i]];
        if (i == chosen || hovered == 20 + i) {
            canvas_round(&canvas, (struct rectangle){r.x + 3, r.y + 3, r.w - 6, r.h - 6}, 5,
                         hovered == 20 + i ? colors.hover : colors.button, 255);
        }
        icon_draw(&canvas, app->icon, r.x + (r.w - 36) / 2, r.y + 16, 36, app->label[0],
                  colors.text);
        const int w = least(canvas_text_width(small, app->label), r.w - 10);
        canvas_text(&canvas, small, r.x + (r.w - w) / 2, r.y + 62, r.w - 10, app->label,
                    colors.text);
    }
    if (searched_length == 0) {
        canvas_text(&canvas, interface, m.x + 130, m.y + 76, m.w - 160,
                    "The other programs in /bin are found by name.", colors.dim);
    }
    canvas_fill(&canvas, m.x + 1, m.y + m.h - 60, m.w - 2, 1, colors.border);
    canvas_text(&canvas, interface, m.x + 36, m.y + m.h - 40, 200, user_name, colors.text);
    for (int thing = THING_POWER; thing <= THING_THEME; thing++) {
        const struct rectangle r = button_place(thing);
        if (hovered == thing) {
            canvas_round(&canvas, r, 5, colors.hover, 255);
        }
        icon_draw(&canvas, thing == THING_POWER ? ICON_POWER : ICON_THEME, r.x + 9, r.y + 9, 18,
                  ' ', colors.text);
    }
    if (power_open) {
        static const char *const labels[] = {"Shut down", "Restart", "Leave the desktop"};
        const struct rectangle first = button_place(THING_OFF);
        const struct rectangle all = {first.x - 5, first.y - 5, first.w + 10, 126};
        canvas_shadow(&canvas, all, SHADOW / 2, colors.shadow);
        canvas_round(&canvas, all, RADIUS, colors.border, 255);
        canvas_round(&canvas, (struct rectangle){all.x + 1, all.y + 1, all.w - 2, all.h - 2},
                     RADIUS - 1, colors.menu, 255);
        for (int i = 0; i < 3; i++) {
            const struct rectangle r = button_place(THING_OFF + i);
            if (hovered == THING_OFF + i) {
                canvas_round(&canvas, r, 5, colors.hover, 255);
            }
            canvas_text(&canvas, interface, r.x + 12, r.y + 9, r.w - 20, labels[i], colors.text);
        }
    }
}

/* ---- The quick settings ---- */

#define QUICK_W     340
#define QUICK_H     (150 + 26 * NOTES_MAX)
#define QUICK_FIRST 110 /* `hovered`: these */
enum { QUICK_DARK = QUICK_FIRST, QUICK_THEME, QUICK_LOCK, QUICK_SETTINGS, QUICK_CLEAR, QUICK_END };
static int quick_open;

static struct rectangle quick_place(void)
{
    return (struct rectangle){width - QUICK_W - 8, BAR_H + 8, QUICK_W, QUICK_H};
}

static void quick_changed(void)
{
    if (quick_open) {
        const struct rectangle r = quick_place();
        changed(r.x - SHADOW, BAR_H, r.w + 2 * SHADOW, r.h + SHADOW + 8);
    }
}

static void show_quick(int open)
{
    if (open != quick_open) {
        quick_changed();
        quick_open = open;
        quick_changed();
        hovered = hovered >= QUICK_FIRST && hovered < QUICK_END ? -1 : hovered;
    }
}

static struct rectangle quick_thing(int thing)
{
    const struct rectangle r = quick_place();
    const int i = thing - QUICK_FIRST;
    return thing == QUICK_CLEAR
               ? (struct rectangle){r.x + r.w - 76, r.y + 104, 64, 26}
               : (struct rectangle){r.x + 12 + i % 2 * 160, r.y + 12 + i / 2 * 44, 156, 38};
}

static int quick_at(int x, int y)
{
    for (int thing = QUICK_FIRST; thing < QUICK_END; thing++) {
        if (is_in(quick_thing(thing), x, y)) {
            return thing;
        }
    }
    return -1;
}

static void draw_quick(void)
{
    if (!quick_open) {
        return;
    }
    const struct rectangle all = quick_place();
    draw_box(all);
    for (int thing = QUICK_FIRST; thing < QUICK_END; thing++) {
        const struct rectangle r = quick_thing(thing);
        const int on = thing == QUICK_DARK && dark;
        char label[32] = "Dark windows";
        if (thing == QUICK_THEME) {
            add(label, add(label, 0, sizeof label, "Theme: "), sizeof label,
                aurora_themes[wallpaper_kind].name);
        } else if (thing != QUICK_DARK) {
            copy_string(label,
                        thing == QUICK_LOCK       ? "Lock"
                        : thing == QUICK_SETTINGS ? "All settings"
                                                  : "Clear",
                        sizeof label);
        }
        if (thing != QUICK_CLEAR || hovered == thing) {
            canvas_round(&canvas, r, 6,
                         hovered == thing ? colors.hover
                         : on             ? colors.link
                                          : colors.button,
                         255);
        }
        const int w = canvas_text_width(interface, label);
        canvas_text(&canvas, interface, r.x + (r.w - w) / 2, r.y + (r.h - 18) / 2, r.w, label,
                    on && hovered != thing ? 0x0b0e1e : colors.text);
    }
    canvas_text(&canvas, bold, all.x + 16, all.y + 108, 200, "Notifications", colors.text);
    for (int i = 0; i < note_count; i++) {
        const int y = all.y + 140 + 26 * i;
        canvas_text(&canvas, small, all.x + 16, y, 40, notes[i].at, colors.dim);
        canvas_text(&canvas, small, all.x + 60, y, all.w - 72, notes[i].text, colors.text);
    }
    if (note_count == 0) {
        canvas_text(&canvas, small, all.x + 16, all.y + 140, 200, "Nothing new", colors.dim);
    }
}

/* ---- Menus ---- */

enum act {
    ACT_OPEN,
    ACT_TERMINAL,
    ACT_FILES,
    ACT_THEME,
    ACT_SETTINGS,
    ACT_SHOW,
    ACT_LOCK,
    ACT_FILL,
    ACT_HIDE,
    ACT_CLOSE,
    ACT_COPY,
    ACT_PASTE,
};
struct choice {
    const char *label;
    enum act act;
};
static struct {
    const struct choice *choices; /* NULL: no menu */
    int count, chosen;            /* -1: none */
    struct rectangle place;
    struct window *window; /* whose it is; NULL: the desktop's */
} menu;
#define MENU_ROW 30

static void menu_changed_place(void)
{
    const struct rectangle r = menu.place;
    changed(r.x - SHADOW, r.y - SHADOW, r.w + 2 * SHADOW, r.h + 2 * SHADOW);
}

static void close_menu(void)
{
    if (menu.choices != NULL) {
        menu_changed_place();
        menu.choices = NULL;
    }
}

static void open_menu(const struct choice *choices, int count, struct window *w, int x, int y)
{
    close_menu();
    menu.choices = choices;
    menu.count = count;
    menu.chosen = -1;
    menu.window = w;
    menu.place = (struct rectangle){0, 0, 190, count * MENU_ROW + 10};
    menu.place.x = least(x, width - menu.place.w);
    menu.place.y = most(least(y, height - menu.place.h), BAR_H);
    menu_changed_place();
}

static int menu_at(int x, int y)
{
    const struct rectangle r = menu.place;
    const int i = (y - r.y - 5) / MENU_ROW;
    return is_in(r, x, y) && y >= r.y + 5 && i < menu.count ? i : -1;
}

static void draw_menu(void)
{
    if (menu.choices == NULL) {
        return;
    }
    const struct rectangle r = menu.place;
    draw_box(r);
    for (int i = 0; i < menu.count; i++) {
        const int y = r.y + 5 + i * MENU_ROW;
        if (i == menu.chosen) {
            canvas_round(&canvas, (struct rectangle){r.x + 5, y, r.w - 10, MENU_ROW}, 5,
                         colors.hover, 255);
        }
        canvas_text(&canvas, interface, r.x + 18, y + 6, r.w - 30, menu.choices[i].label,
                    colors.text);
    }
}

/* ---- The lock screen ---- */

static int asks_password; /* the user has one; else any key opens it */
static char secret[64];
static size_t secret_length;
static const char *lock_message = "";

static void middle_text(int scale, int y, const char *text, unsigned int color)
{
    canvas_pixel_text(&canvas, scale, (width - scale * PIXEL_TEXT_W * (int)strlen(text)) / 2, y,
                      width, text, color);
}

static void draw_lock(void)
{
    const int top = height / 5;
    char date[40] = "", hour[6];
    (void)date_text(date, sizeof date);
    copy_string(hour, clock_text[0], sizeof hour);
    middle_text(14, top, hour, 0xf2f4f8);
    middle_text(3, top + 150, date, colors.link_text);
    const struct rectangle r = {width / 2 - 170, height * 3 / 5, 340, 120};
    canvas_round(&canvas, r, 12, 0x161a2a, 200);
    canvas_round(&canvas, (struct rectangle){r.x, r.y, r.w, 2}, 1, colors.link_text, 200);
    middle_text(2, r.y + 16, user_name, colors.text);
    if (asks_password) {
        const struct rectangle field = {r.x + 30, r.y + 44, r.w - 60, 34};
        canvas_round(&canvas, field, 5, colors.link, 255);
        canvas_round(&canvas,
                     (struct rectangle){field.x + 1, field.y + 1, field.w - 2, field.h - 2}, 4,
                     0x0d1020, 255);
        for (int i = 0; i < least((int)secret_length, 20); i++) {
            canvas_round(&canvas, (struct rectangle){field.x + 14 + 12 * i, field.y + 13, 8, 8}, 4,
                         colors.text, 255);
        }
    }
    const char *hint = asks_password ? "Your password, and Enter" : "Press a key to go on";
    middle_text(2, r.y + (asks_password ? 90 : 60), lock_message[0] != '\0' ? lock_message : hint,
                colors.dim);
}

/* ---- Places at the screen's edges, and Alt+Tab ----------------------------------- */

static enum place target;  /* where the window being dragged goes if it is dropped */
static int dragging;       /* the front window: 1 by its title, 2 by its edges */
static int switching = -1; /* the window Alt+Tab is on: from the front one, 0 */

static struct rectangle place_of(enum place place)
{
    const int w = width / 2, h = (height - BAR_H) / 2, top = BAR_H;
    const int right = place == RIGHT_HALF || place == TOP_RIGHT || place == LOW_RIGHT;
    const int low = place == LOW_LEFT || place == LOW_RIGHT;
    const int half = place == LEFT_HALF || place == RIGHT_HALF;
    if (place == MAXIMIZED) {
        return (struct rectangle){0, top, width, height - top};
    }
    return (struct rectangle){right ? w : 0, low ? top + h : top, right ? width - w : w,
                              half  ? height - top
                              : low ? height - top - h
                                    : h};
}

static void draw_target(void)
{
    if (target != FREE) {
        const struct rectangle r = place_of(target);
        canvas_round(&canvas, (struct rectangle){r.x + 6, r.y + 6, r.w - 12, r.h - 12}, RADIUS,
                     colors.link, 90);
    }
}

static struct rectangle switcher_place(void)
{
    const int tile = least(150, (width - 60) / most(open_count, 1));
    const int w = open_count * tile + 20;
    return (struct rectangle){(width - w) / 2, (height - 130) / 2, w, 130};
}

static void switcher_changed(void)
{
    const struct rectangle r = switcher_place();
    changed(r.x - SHADOW, r.y - SHADOW, r.w + 2 * SHADOW, r.h + 2 * SHADOW);
}

static void draw_switcher(void)
{
    if (switching < 0) {
        return;
    }
    const struct rectangle r = switcher_place();
    const int tile = (r.w - 20) / open_count;
    canvas_shadow(&canvas, r, SHADOW, colors.shadow);
    canvas_round(&canvas, r, RADIUS, colors.border, 255);
    canvas_round(&canvas, (struct rectangle){r.x + 1, r.y + 1, r.w - 2, r.h - 2}, RADIUS - 1,
                 colors.menu, 255);
    for (int i = 0; i < open_count; i++) {
        const struct window *w = stack[open_count - 1 - i];
        const int x = r.x + 10 + i * tile;
        if (i == switching) {
            canvas_round(&canvas, (struct rectangle){x + 3, r.y + 10, tile - 6, 110}, 6,
                         colors.link, 255);
            canvas_round(&canvas, (struct rectangle){x + 5, r.y + 12, tile - 10, 106}, 5,
                         colors.button, 255);
        }
        char title[COLUMNS];
        title_of(w, title, sizeof title);
        icon_draw(&canvas, icon_of(w), x + (tile - 48) / 2, r.y + 24, 48, w->name[0], colors.text);
        const int wide = least(canvas_text_width(small, title), tile - 20);
        canvas_text(&canvas, small, x + (tile - wide) / 2, r.y + 86, tile - 20, title, colors.text);
    }
}

/* Say which window is in front, if it was not said yet. */
static void say_front(void)
{
    static char said[COLUMNS];
    char title[COLUMNS] = "the desktop";
    if (locked) {
        copy_string(title, "the lock screen", sizeof title);
    } else if (menu.choices != NULL) {
        copy_string(title, "a menu", sizeof title);
    } else if (quick_open) {
        copy_string(title, "the quick settings", sizeof title);
    } else if (start_open) {
        copy_string(title, "Start", sizeof title);
    } else if (front() != NULL) {
        title_of(front(), title, sizeof title);
    }
    if (strcmp(title, said) != 0) {
        copy_string(said, title, sizeof said);
        print("[desk] in front: ");
        print(title);
        print("\n");
    }
}

/* Bring the frame and the screen up to date. */
static void redraw(void)
{
    static int no_window = 1; /* in front: then one of the icons is chosen */
    if (no_window != (front() == NULL)) {
        no_window = !no_window;
        shortcuts_changed();
    }
    if (damage.w == 0) {
        return;
    }
    canvas.clip = damage;
    damage.w = 0;
    if (locked) { /* nothing else is seen */
        draw_background();
        draw_lock();
        show(canvas.clip);
        say_front();
        return;
    }
    /* Nothing is seen under a window that fills the screen. */
    int lowest = 0;
    for (int i = 0; i < open_count; i++) {
        lowest = stack[i]->place == MAXIMIZED && !stack[i]->minimized ? i : lowest;
    }
    if (open_count == 0 || stack[lowest]->place != MAXIMIZED || stack[lowest]->minimized) {
        draw_background();
        draw_shortcuts();
        draw_clock();
        draw_weather();
    }
    for (int i = lowest; i < open_count; i++) {
        if (i == open_count - 1) {
            draw_target();
        }
        if (!stack[i]->minimized) {
            draw_window(stack[i], stack[i] == front());
        }
    }
    draw_bar();
    draw_start();
    draw_quick();
    draw_switcher();
    draw_note();
    draw_menu();
    show(canvas.clip);
    if (canvas_common(pointer_place(), canvas.clip).w != 0) {
        show_pointer();
    }
    say_front();
}

static void set_theme(int to_dark)
{
    dark = to_dark;
    colors.link = aurora_themes[wallpaper_kind].accent;
    colors.link_text = aurora_themes[wallpaper_kind].accent_text;
    if (wallpaper != NULL) {
        aurora_draw(wallpaper, (unsigned int)width, (unsigned int)height, 1,
                    (size_t)wallpaper_kind);
    }
    changed(0, 0, width, height);
}

/* ---- A terminal's text --------------------------------------------------------- */

static void clear_cells(struct window *w, int row, int from, int to)
{
    for (int column = from; column < to; column++) {
        w->text[row][column] = ' ';
        w->colors[row][column] = TERMINAL_TEXT;
    }
}

static void clear_window(struct window *w)
{
    for (int row = 0; row < ROWS_MAX; row++) {
        clear_cells(w, row, 0, COLUMNS_MAX);
    }
    w->row = w->column = 0;
}

/* The first `lines` are gone, and the others move up. */
static void scroll(struct window *w, int lines)
{
    for (int row = 0; row < w->rows; row++) {
        for (int column = 0; row + lines < w->rows && column < COLUMNS_MAX; column++) {
            w->text[row][column] = w->text[row + lines][column];
            w->colors[row][column] = w->colors[row + lines][column];
        }
        if (row + lines >= w->rows) {
            clear_cells(w, row, 0, COLUMNS_MAX);
        }
    }
}

static void new_line(struct window *w)
{
    w->column = 0;
    if (w->row + 1 < w->rows) {
        w->row++;
    } else {
        scroll(w, 1);
    }
}

/* The text of a window whose size changed: the line with the cursor stays in
 * it. Longer lines are cut, and whole again in a larger one. */
static void fit_text(struct window *w)
{
    const struct rectangle in = inside_of(w);
    const int rows = most(least(in.h / CELL_H, ROWS_MAX), 1);
    if (w->row >= rows) {
        scroll(w, w->row - rows + 1);
        w->row = rows - 1;
    }
    w->rows = rows;
    w->columns = least((in.w - 2 * PADDING) / CELL_W, COLUMNS_MAX);
    w->column = least(w->column, w->columns - 1);
    for (int row = rows; row < ROWS_MAX; row++) { /* what a larger one shows then */
        clear_cells(w, row, 0, COLUMNS_MAX);
    }
}

/* The end of ESC [ numbers `c`: colors, the cursor's place, clearing. */
static void escape_ends(struct window *w, char c)
{
    static const unsigned int ansi[16] = {
        0x505868, 0xff6b6b, 0x7ce38b, 0xf5d56e, 0x6ca8ff, 0xd08cff, 0x5ed6e0, 0xd0d0d0,
        0x808898, 0xff8f8f, 0xa6f5b0, 0xffe89a, 0x9cc6ff, 0xe6b3ff, 0x9af0f5, 0xffffff,
    };
    const int first = w->numbers[0], second = w->numbers[1];
    if (c == 'm') {
        w->color = first >= 30 && first < 38   ? ansi[first - 30]
                   : first >= 90 && first < 98 ? ansi[first - 90 + 8]
                                               : TERMINAL_TEXT;
    } else if (c == 'H') {
        w->row = least(most(first, 1), w->rows) - 1;
        w->column = least(most(second, 1), w->columns) - 1;
    } else if (c == 'J') {
        const int row = w->row, column = w->column;
        clear_window(w);
        w->row = row;
        w->column = column;
    } else if (c == 'K') {
        clear_cells(w, w->row, w->column, COLUMNS_MAX);
    }
}

static void put(struct window *w, char c)
{
    if (w->escape == 1) {
        w->escape = c == '[' ? 2 : 0;
        w->count = 0;
        for (int i = 0; i < 4; i++) {
            w->numbers[i] = 0;
        }
    } else if (w->escape == 2) {
        if (c >= '0' && c <= '9') {
            w->numbers[w->count] = least(w->numbers[w->count] * 10 + (c - '0'), 999);
        } else if (c == ';') {
            w->count = least(w->count + 1, 3);
        } else if (c >= '@') {
            escape_ends(w, c);
            w->escape = 0;
        }
    } else if (c == 27) {
        w->escape = 1;
    } else if (c == '\n') {
        new_line(w);
    } else if (c == '\r') {
        w->column = 0;
    } else if (c == '\b') {
        if (w->column == 0 && w->row > 0) { /* a line that is typed may go over several */
            w->row--;
            w->column = w->columns;
        }
        w->column = most(w->column - 1, 0);
    } else if (c == '\t') {
        w->column = least((w->column / 8 + 1) * 8, w->columns - 1);
    } else if ((unsigned char)c >= ' ') {
        w->text[w->row][w->column] = c;
        w->colors[w->row][w->column] = w->color;
        if (++w->column >= w->columns) {
            new_line(w);
        }
    }
}

static void put_text(struct window *w, const char *text, size_t length)
{
    for (size_t i = 0; i < length; i++) {
        put(w, text[i]);
    }
}

/* ---- Windows ------------------------------------------------------------------- */

static void window_changed(const struct window *w)
{
    if (!w->minimized) {
        changed(w->x - SHADOW, w->y + SHADOW_Y - SHADOW, w->w + 2 * SHADOW, w->h + 2 * SHADOW);
    }
}

static void bar_changed(void)
{
    changed(0, 0, width, BAR_H);
}

/* Take stack[i] out; what is above it moves down. */
static struct window *unstack(int i)
{
    struct window *w = stack[i];
    open_count--;
    for (; i < open_count; i++) {
        stack[i] = stack[i + 1];
    }
    return w;
}

static void to_front(int i)
{
    if (front() != NULL) {
        window_changed(front());
    }
    stack[open_count] = unstack(i);
    stack[open_count++]->minimized = 0;
    window_changed(front());
    bar_changed();
}

static void minimize(int i)
{
    window_changed(stack[i]);
    struct window *w = unstack(i);
    for (int k = open_count++; k > 0; k--) {
        stack[k] = stack[k - 1];
    }
    stack[0] = w;
    w->minimized = 1;
    if (front() != NULL) {
        window_changed(front());
    }
    bar_changed();
}

/* All windows out of the way; or, if they are, back. */
static void show_desktop(void)
{
    const int hide = front() != NULL;
    for (int i = 0; i < open_count; i++) {
        stack[i]->minimized = hide;
    }
    changed(0, 0, width, height);
}

static struct window *new_window(void)
{
    struct window *w = NULL;
    for (int i = 0; i < WINDOWS_MAX && w == NULL; i++) {
        w = windows[i].open ? NULL : &windows[i];
    }
    if (w == NULL) {
        return NULL;
    }
    if (front() != NULL) {
        window_changed(front());
    }
    const int step = (int)(w - windows);
    w->open = 1;
    w->title[0] = '\0';
    w->close_asked = 0;
    w->hold = w->ended = 0;
    w->memory = NULL;
    w->picture = 0;
    w->inputs = 0;
    w->number = 0;
    w->color = TERMINAL_TEXT;
    w->escape = 0;
    w->x = most(least(180 + 70 * step, width - WINDOW_W - 10), 0);
    w->y = most(least(BAR_H + 26 + 50 * step, height - WINDOW_H - 10), BAR_H);
    w->w = WINDOW_W;
    w->h = WINDOW_H;
    w->place = FREE;
    w->minimized = 0;
    clear_window(w);
    fit_text(w);
    stack[open_count++] = w;
    window_changed(w);
    bar_changed();
    return w;
}

/* What was copied last, in any window. */
static char copied[WINDOW_CLIP_MAX];
static unsigned int copied_length;

/* Not for a shell's window: what runs there may have fewer rights than desk. */
static void give_copied(struct window *w)
{
    if (w->memory == NULL || !w->hold || w->ended) {
        return;
    }
    for (unsigned int i = 0; i < copied_length; i++) {
        w->memory->clip[i] = copied[i];
    }
    w->memory->clip_length = copied_length;
}

static void give_copied_to_all(void)
{
    for (int i = 0; i < open_count; i++) {
        give_copied(stack[i]);
    }
}

/* What the program put in its memory to copy. Control characters, which a
 * terminal would take for keys, are left out. */
static void take_copied(const struct window *w)
{
    const unsigned int length = *(volatile unsigned int *)&w->memory->clip_length;
    copied_length = 0;
    for (unsigned int i = 0; i < length && i < WINDOW_CLIP_MAX; i++) {
        const char c = *(volatile char *)&w->memory->clip[i];
        if (c == '\n' || c == '\t' || ((unsigned char)c >= ' ' && c != 127)) {
            copied[copied_length++] = c;
        }
    }
    give_copied_to_all();
}

/* The text seen in a terminal, without the empty ends of its lines. */
static void copy_terminal(const struct window *w)
{
    copied_length = 0;
    unsigned int end = 0; /* of the last line with something in it */
    for (int row = 0; row < w->rows; row++) {
        int length = w->columns;
        while (length > 0 && w->text[row][length - 1] == ' ') {
            length--;
        }
        for (int i = 0; i < length; i++) {
            copied[copied_length++] = w->text[row][i];
        }
        end = length > 0 ? copied_length : end;
        copied[copied_length++] = '\n';
    }
    copied_length = end;
    give_copied_to_all();
    notify("The terminal's text was copied", "");
}

/* Typed into the terminal, as far as its program takes it. */
static void paste_terminal(const struct window *w)
{
    for (unsigned int i = 0; i < copied_length && ready(1ul << w->to) > 0; i++) {
        write_fd(w->to, &copied[i], 1);
    }
}

/* Start the program, with an argument unless that is NULL, in a window. */
static void open_program(const char *path, const char *argument)
{
    long in[2], out[2];
    if (open_count == WINDOWS_MAX) {
        notify("Six windows are open: close one first", "");
        return;
    }
    if (pipe(in) != 0) {
        return;
    }
    if (pipe(out) != 0) {
        close(in[0]);
        close(in[1]);
        return;
    }
    char *const args[] = {(char *)path, (char *)argument, NULL};
    /* To draw in; a shell lends it to what it starts. Without memory for it
     * the program still runs, with its text. */
    const long memory = share(sizeof(struct window_memory));
    const struct spawn_share s = {{environ, in[0], out[1]}, (void *)memory};
    if (memory >= 0) {
        ((struct window_memory *)memory)->width = WINDOW_WIDTH;
        ((struct window_memory *)memory)->height = WINDOW_HEIGHT;
        ((struct window_memory *)memory)->dark = dark;
        ((struct window_memory *)memory)->wallpaper = wallpaper_kind;
    }
    const long id = memory < 0 ? spawn_io(path, args, &s.io) : spawn_shared(path, args, &s);
    close(in[0]); /* the child has these: its end is then the pipes' */
    close(out[1]);
    struct window *w = id < 0 ? NULL : new_window();
    if (w == NULL) {
        notify(path, ": it could not be started");
        close(in[1]);
        close(out[0]);
        if (memory >= 0) {
            munmap((void *)memory, sizeof(struct window_memory));
        }
        return;
    }
    w->memory = memory < 0 ? NULL : (struct window_memory *)memory;
    w->id = id;
    w->to = in[1];
    w->from = out[0];
    w->number = ++terminals_made;
    w->hold = strcmp(path, "/bin/sh") != 0;
    const char *name = path;
    for (const char *c = path; *c != '\0'; c++) {
        name = *c == '/' ? c + 1 : name;
    }
    copy_string(w->name, name, sizeof w->name);
    give_copied(w);
}

static void end_program(struct window *w)
{
    kill(w->id); /* if it has not ended by itself */
    close(w->to);
    close(w->from);
    wait_program(w->id);
    if (w->memory != NULL) {
        munmap(w->memory, sizeof *w->memory);
        w->memory = NULL;
        w->picture = 0;
    }
}

/* Tell the program in picture `w`; lost if it is far behind with its input. */
static void send_input(struct window *w, struct window_input input)
{
    if (w->inputs - __atomic_load_n(&w->memory->tail, __ATOMIC_ACQUIRE) >= WINDOW_INPUTS) {
        return;
    }
    w->memory->inputs[w->inputs++ % WINDOW_INPUTS] = input;
    __atomic_store_n(&w->memory->head, w->inputs, __ATOMIC_RELEASE);
    if (ready(1ul << w->to) > 0) { /* else it has bytes enough to wake it */
        write_fd(w->to, "", 1);    /* the NUL */
    }
}

static void close_window(int i)
{
    close_menu(); /* it may be this one's */
    hovered_window = NULL;
    dragging = 0;
    target = FREE;
    if (switching >= 0) {
        changed(0, 0, width, height); /* fewer of them */
        switching = -1;
    }
    window_changed(stack[i]);
    struct window *w = unstack(i);
    if (!w->ended) {
        end_program(w);
    }
    w->open = 0;
    if (front() != NULL) {
        window_changed(front());
    }
    bar_changed();
}

/* Whether it was told to close and has not even read that. */
static int is_deaf(const struct window *w)
{
    const unsigned int unread = w->inputs - __atomic_load_n(&w->memory->tail, __ATOMIC_ACQUIRE);
    return unread >= WINDOW_INPUTS || (w->close_asked && w->inputs - w->close_input <= unread);
}

/* As the cross and Alt+F4 do. A WINDOW_APP is told, so that it can ask about
 * what is not saved; ended, if it was told before and has not even read that. */
static void ask_to_close(int i)
{
    struct window *w = stack[i];
    if (!w->picture || !w->hold || (w->memory->opened & WINDOW_APP) == 0) {
        close_window(i);
        return;
    }
    if (is_deaf(w)) {
        close_window(i);
        return;
    }
    w->close_asked = 1;
    w->close_input = w->inputs;
    send_input(w, (struct window_input){.key = WINDOW_CLOSE});
}

/* What happens when all windows are closed, which they are asked to be. */
static enum { STAY, TURN_OFF, RESTART, LEAVE } leaving;
static unsigned long leaving_since;

static void leave(int how)
{
    leaving = how;
    leaving_since = time_ms();
    for (int i = open_count - 1; i >= 0; i--) {
        ask_to_close(i);
    }
}

/* Windows of programs that do not even read that they are to end go after 3
 * seconds; those that ask the user something wait for the answer. */
static void close_the_deaf(void)
{
    for (int i = open_count - 1; i >= 0 && time_ms() - leaving_since > 3000; i--) {
        if (is_deaf(stack[i])) { /* only programs with a picture are still open */
            close_window(i);
        }
    }
}

/* ---- What programs ask for ---------------------------------------------------- */

static void tell_all(int key)
{
    for (int i = 0; i < open_count; i++) {
        if (stack[i]->memory != NULL && !stack[i]->ended) {
            stack[i]->memory->dark = dark;
            stack[i]->memory->wallpaper = wallpaper_kind;
            if (stack[i]->picture) {
                send_input(stack[i], (struct window_input){.key = key});
            }
        }
    }
}

/* The theme and the wallpaper are kept as "dark 0" or "light 3". */
static const char *settings_path(void)
{
    static char path[PATH_MAX_LENGTH + 1];
    return home_path("/desk.conf", path, sizeof path);
}

static void choose_look(int to_dark, int which)
{
    char text[] = "light 0\n";
    wallpaper_kind = which;
    set_theme(to_dark);
    tell_all(WINDOW_CHANGED);
    copy_string(text, dark ? "dark 0\n" : "light 0\n", sizeof text);
    text[strlen(text) - 2] = (char)('0' + which);
    (void)write_file(settings_path(), text, strlen(text)); /* else only until the end */
}

static void load_look(void)
{
    char text[16] = "";
    const long size = read_file(settings_path(), text, sizeof text - 1);
    const char *space = strchr(text, ' ');
    if (size > 0 && space != NULL && space[1] >= '0' && space[1] < '0' + AURORA_THEMES) {
        wallpaper_kind = space[1] - '0';
        dark = text[0] != 'l';
    }
    set_theme(dark);
}

static void run_app(const struct app *app)
{
    for (int i = open_count - 1; i >= 0 && app->single; i--) {
        if (strcmp(stack[i]->name, app->name) == 0) {
            to_front(i);
            return;
        }
    }
    char path[PATH_MAX_LENGTH + 1];
    if (path_resolve("/bin", app->name, path, sizeof path)) {
        open_program(path, NULL);
    }
}

static int ends_with(const char *text, const char *end)
{
    const size_t length = strlen(text), n = strlen(end);
    return length >= n && strcmp(text + length - n, end) == 0;
}

/* What is at `path`, in a window that suits it. */
static void open_path(const char *path)
{
    struct file_stat info;
    char start[4] = "";
    if (stat(path, &info) != 0) {
        return;
    }
    const int runs = !info.directory && read_file(path, start, 4) == 4 && start[0] == 0x7f &&
                     start[1] == 'E' && start[2] == 'L' && start[3] == 'F';
    if (runs) {
        open_program(path, NULL);
    } else {
        open_program(info.directory                  ? "/bin/files"
                     : ends_with(path, ".csv")       ? "/bin/sheets"
                     : ends_with(path, ".slides.md") ? "/bin/slides"
                     : ends_with(path, ".md")        ? "/bin/writer"
                                                     : "/bin/notepad",
                     path);
    }
}

/* If `text` starts with `word`, what comes after it; else NULL. */
static const char *after(const char *text, const char *word)
{
    const size_t n = strlen(word);
    return strncmp(text, word, n) == 0 ? text + n : NULL;
}

static void do_request(struct window *w)
{
    char text[WINDOW_REQUEST_MAX];
    if (w->memory == NULL || __atomic_load_n(&w->memory->asked, __ATOMIC_ACQUIRE) == 0) {
        return;
    }
    for (size_t i = 0; i < sizeof text; i++) { /* once: the program can change it */
        const char c = *(volatile char *)&w->memory->request[i];
        text[i] = c == '\0' || (c >= ' ' && c < 127) ? c : '?';
    }
    text[sizeof text - 1] = '\0';
    __atomic_store_n(&w->memory->asked, 0, __ATOMIC_RELEASE);
    /* A shell's window is lent to whatever it starts, which may have fewer
     * rights than desk: nothing is done for those. */
    if (!w->hold) {
        return;
    }
    const char *of;
    if ((of = after(text, "title ")) != NULL) {
        copy_string(w->title, of, sizeof w->title);
        changed(w->x, w->y, w->w, TITLE_H);
    } else if ((of = after(text, "open ")) != NULL) {
        open_path(of);
    } else if ((of = after(text, "run ")) != NULL) {
        if (app_named(of) != NULL) {
            run_app(app_named(of));
        }
    } else if ((of = after(text, "theme ")) != NULL) {
        choose_look(strcmp(of, "dark") == 0, wallpaper_kind);
    } else if ((of = after(text, "wallpaper ")) != NULL) {
        choose_look(dark, of[0] >= '0' && of[0] < '0' + AURORA_THEMES ? of[0] - '0' : 0);
    } else if ((of = after(text, "end ")) != NULL) {
        const long id = parse_number(of);
        for (int i = open_count - 1; i >= 0; i--) {
            if (stack[i]->id == id && !stack[i]->ended) {
                close_window(i);
                break;
            }
        }
    } else if (strcmp(text, "stay") == 0) {
        w->close_asked = 0;
        leaving = STAY;
    } else if (strcmp(text, "copy") == 0) {
        take_copied(w);
    }
}

/* ---- Moving and resizing ----------------------------------------------------------- */

static void set_rectangle(struct window *w, struct rectangle r)
{
    window_changed(w);
    const int resized = r.w != w->w || r.h != w->h;
    w->x = r.x;
    w->y = r.y;
    w->w = r.w;
    w->h = r.h;
    window_changed(w);
    if (!resized) {
        return;
    }
    fit_text(w);
    if (w->memory != NULL) {
        const struct rectangle in = inside_of(w);
        w->memory->width = least(in.w, WINDOW_WIDTH_MAX);
        w->memory->height = least(in.h, WINDOW_HEIGHT_MAX);
        if (w->picture) {
            send_input(w, (struct window_input){.key = WINDOW_CHANGED});
        }
    }
}

static void put_at(struct window *w, enum place place)
{
    if (w->place == FREE && place != FREE) {
        w->normal = (struct rectangle){w->x, w->y, w->w, w->h};
    }
    if (w->place != place) {
        window_changed(w);
        w->place = place;
        set_rectangle(w, place == FREE ? w->normal : place_of(place));
    }
}

/* Super and an arrow, for the front window. */
static void move_place(int key)
{
    static const unsigned char next[HIDDEN][4] = {
        /* up, down, left, right */
        [FREE] = {MAXIMIZED, HIDDEN, LEFT_HALF, RIGHT_HALF},
        [MAXIMIZED] = {MAXIMIZED, FREE, LEFT_HALF, RIGHT_HALF},
        [LEFT_HALF] = {TOP_LEFT, LOW_LEFT, LEFT_HALF, FREE},
        [RIGHT_HALF] = {TOP_RIGHT, LOW_RIGHT, FREE, RIGHT_HALF},
        [TOP_LEFT] = {MAXIMIZED, LEFT_HALF, TOP_LEFT, TOP_RIGHT},
        [TOP_RIGHT] = {MAXIMIZED, RIGHT_HALF, TOP_LEFT, TOP_RIGHT},
        [LOW_LEFT] = {LEFT_HALF, HIDDEN, LOW_LEFT, LOW_RIGHT},
        [LOW_RIGHT] = {RIGHT_HALF, HIDDEN, LOW_LEFT, LOW_RIGHT},
    };
    if (front() == NULL) {
        return;
    }
    const enum place to = next[front()->place][key - KEY_CODE_SUPER_UP];
    if (to == HIDDEN) {
        minimize(open_count - 1);
    } else {
        put_at(front(), to);
    }
}

static int dragged_sides;        /* these */
static int grab_x, grab_y;       /* the pointer in the window; or where the drag began */
static struct rectangle grabbed; /* the window then */

/* The place a window dropped at (x, y) takes. */
static enum place place_at(int x, int y)
{
    const int corner = height / 6;
    if (x <= 2 || x >= width - 3) {
        const int right = x > 2;
        return y < BAR_H + corner    ? (right ? TOP_RIGHT : TOP_LEFT)
               : y > height - corner ? (right ? LOW_RIGHT : LOW_LEFT)
                                     : (right ? RIGHT_HALF : LEFT_HALF);
    }
    return y < BAR_H / 2 ? MAXIMIZED : FREE;
}

/* The pointer moved with the button held. */
static void drag(int x, int y)
{
    struct window *w = front();
    if (dragging == 1) {
        if (w->place != FREE) {
            const int dx = x - w->x - grab_x, dy = y - w->y - grab_y;
            if (dx * dx + dy * dy < 25) {
                return; /* not a drag yet */
            }
            /* Its own size again, with the pointer as far along the title. */
            grab_x = grab_x * w->normal.w / w->w;
            w->normal.x = x - grab_x;
            w->normal.y = y - grab_y;
            put_at(w, FREE);
        }
        set_rectangle(w, (struct rectangle){least(most(x - grab_x, 60 - w->w), width - 60),
                                            least(most(y - grab_y, BAR_H), height - TITLE_H), w->w,
                                            w->h});
        const enum place now = place_at(x, y);
        if (now != target) {
            target = now;
            changed(0, BAR_H, width, height - BAR_H);
        }
        return;
    }
    const int dx = x - grab_x, dy = y - grab_y;
    struct rectangle r = grabbed;
    if ((dragged_sides & SIDE_LEFT) != 0) {
        r.w = most(r.w - dx, SMALL_W);
        r.x = grabbed.x + grabbed.w - r.w;
    } else if ((dragged_sides & SIDE_RIGHT) != 0) {
        r.w = most(r.w + dx, SMALL_W);
    }
    if ((dragged_sides & SIDE_TOP) != 0) {
        r.h = least(most(r.h - dy, SMALL_H), grabbed.y + grabbed.h - BAR_H);
        r.y = grabbed.y + grabbed.h - r.h;
    } else if ((dragged_sides & SIDE_LOW) != 0) {
        r.h = most(r.h + dy, SMALL_H);
    }
    w->place = FREE;
    set_rectangle(w, r);
}

static void drop(void)
{
    if (dragging == 1 && target != FREE) {
        const enum place place = target;
        target = FREE;
        changed(0, BAR_H, width, height - BAR_H);
        put_at(front(), place);
    }
    dragging = 0;
}

/* The window at (x, y), its edges for the mouse too; -1: none. */
static int window_at(int x, int y)
{
    for (int i = open_count - 1; i >= 0 && !stack[i]->minimized && y >= BAR_H; i--) {
        const struct window *w = stack[i];
        const int grip = w->place == MAXIMIZED ? 0 : GRIP;
        if (is_in((struct rectangle){w->x - grip, w->y - grip, w->w + 2 * grip, w->h + 2 * grip}, x,
                  y)) {
            return i;
        }
    }
    return -1;
}

/* Which edges of the window are at (x, y): SIDE_... */
static int sides_at(const struct window *w, int x, int y)
{
    if (w->place == MAXIMIZED) {
        return 0;
    }
    const int left = x < w->x + 2, right = x >= w->x + w->w - 2;
    const int top = y < w->y + 2, low = y >= w->y + w->h - 2;
    if (!left && !right && !top && !low) {
        return 0;
    }
    /* Near a corner, both. */
    const int near = 14;
    return (left || x < w->x + near ? SIDE_LEFT : 0) |
           (right || x >= w->x + w->w - near ? SIDE_RIGHT : 0) |
           (top || y < w->y + near ? SIDE_TOP : 0) |
           (low || y >= w->y + w->h - near ? SIDE_LOW : 0);
}

static int button_at(const struct window *w, int x, int y)
{
    for (int button = BUTTON_HIDE; button <= BUTTON_CLOSE; button++) {
        if (is_in(title_button(w, button), x, y)) {
            return button;
        }
    }
    return -1;
}

/* Show what the pointer is on; the edges that a drag from there would move. */
static int hover(int x, int y)
{
    if (dragging != 0) {
        return dragging == 2 ? dragged_sides : 0;
    }
    if (menu.choices != NULL) {
        const int on = menu_at(x, y);
        if (on >= 0 && on != menu.chosen) {
            menu.chosen = on;
            menu_changed_place();
        }
        return 0;
    }
    int now = item_at(x, y), sides = 0;
    const struct window *w = NULL;
    if (now < 0 && quick_open) {
        now = quick_at(x, y);
    } else if (now < 0 && start_open) {
        now = thing_at(x, y);
    } else if (now < 0 && window_at(x, y) >= 0) {
        w = stack[window_at(x, y)];
        sides = sides_at(w, x, y);
        now = sides != 0 ? -1 : button_at(w, x, y);
    }
    w = now >= BUTTON_HIDE ? w : NULL;
    if (now == hovered && w == hovered_window) {
        return sides;
    }
    if (hovered_window != NULL) {
        changed(hovered_window->x, hovered_window->y, hovered_window->w, TITLE_H);
    }
    if (w != NULL) {
        changed(w->x, w->y, w->w, TITLE_H);
    }
    if (start_open && (now >= 20 || hovered >= 20)) {
        menu_changed();
    }
    if (now != hovered) {
        quick_changed();
    }
    if ((now >= 0 && now < 20) || (hovered >= 0 && hovered < 20)) {
        bar_changed();
    }
    hovered = now;
    hovered_window = w;
    return sides;
}

/* ---- Input ----------------------------------------------------------------------- */

static void open_program(const char *path, const char *argument);
static void open_shortcut(int i);

static void lock(void)
{
    unsigned long size[2];
    if (take_screen_keys(size, CTRL_C_NEVER) != 0) {
        notify("The screen could not be locked", "");
        return;
    }
    close_menu();
    show_start(0);
    show_quick(0);
    drop();
    switching = -1;
    leaving = STAY; /* else it could end here, with the shell open to anyone */
    asks_password = check_password(NULL) != 0;
    lock_message = "";
    secret_length = 0;
    locked = 1;
    changed(0, 0, width, height);
}

static void unlock(void)
{
    unsigned long size[2];
    (void)take_screen_keys(size, CTRL_C_IS_KEY);
    locked = 0;
    changed(0, 0, width, height);
}

static void lock_key(int key)
{
    if (!asks_password) {
        unlock();
        return;
    }
    if (key == '\n' || key == '\r') {
        lock_message = "...";
        changed(0, 0, width, height);
        redraw();
        secret[secret_length] = '\0';
        const int right = check_password(secret) == 1;
        for (size_t i = 0; i < sizeof secret; i++) {
            *(volatile char *)&secret[i] = '\0';
        }
        secret_length = 0;
        lock_message = "That is not the password";
        if (right) {
            unlock();
        }
    } else if (key == '\b') {
        secret_length -= secret_length > 0;
    } else if (key == 27) {
        secret_length = 0;
    } else if (key >= ' ' && key < 127 && secret_length + 1 < sizeof secret) {
        secret[secret_length++] = (char)key;
        lock_message = "";
    }
    changed(0, 0, width, height);
}

static void do_choice(enum act act)
{
    struct window *w = menu.window;
    int i = open_count - 1;
    close_menu();
    while (w != NULL && i >= 0 && stack[i] != w) {
        i--;
    }
    if (w != NULL && i < 0) {
        return; /* it is gone */
    }
    switch (act) {
    case ACT_OPEN:
        open_shortcut(selected);
        break;
    case ACT_TERMINAL:
        open_program("/bin/sh", NULL);
        break;
    case ACT_FILES:
        run_app(app_named("files"));
        break;
    case ACT_THEME:
        choose_look(dark, (wallpaper_kind + 1) % AURORA_THEMES);
        break;
    case ACT_SETTINGS:
        run_app(app_named("settings"));
        break;
    case ACT_SHOW:
        show_desktop();
        break;
    case ACT_LOCK:
        lock();
        break;
    case ACT_FILL:
        to_front(i);
        put_at(w, w->place == MAXIMIZED ? FREE : MAXIMIZED);
        break;
    case ACT_HIDE:
        minimize(i);
        break;
    case ACT_CLOSE:
        ask_to_close(i);
        break;
    case ACT_COPY:
        copy_terminal(w);
        break;
    case ACT_PASTE:
        paste_terminal(w);
        break;
    }
}

static void menu_key(int key)
{
    if (key == KEY_CODE_DOWN || key == KEY_CODE_UP) {
        menu.chosen = key == KEY_CODE_DOWN ? (menu.chosen + 1) % menu.count
                                           : (menu.chosen <= 0 ? menu.count : menu.chosen) - 1;
        menu_changed_place();
    } else if ((key == '\n' || key == '\r') && menu.chosen >= 0) {
        do_choice(menu.choices[menu.chosen].act);
    } else {
        close_menu();
    }
}

static int shortcut_at(int x, int y)
{
    int i = SHORTCUTS - 1;
    while (i >= 0 && !is_in(slot_place(i), x, y)) {
        i--;
    }
    return i;
}

static void select_shortcut(int i);

/* The right button, but not in what a program drew: that has menus of its own. */
static void right_click(int x, int y)
{
    static const struct choice desktop[] = {
        {"New terminal", ACT_TERMINAL}, {"Files", ACT_FILES},       {"Next theme", ACT_THEME},
        {"Settings", ACT_SETTINGS},     {"Show windows", ACT_SHOW}, {"Lock", ACT_LOCK}};
    static const struct choice icon[] = {{"Open", ACT_OPEN}};
    static const struct choice title[] = {
        {"Maximize or restore", ACT_FILL}, {"Minimize", ACT_HIDE}, {"Close", ACT_CLOSE}};
    static const struct choice terminal[] = {{"Copy the text", ACT_COPY}, {"Paste", ACT_PASTE}};
    show_start(0);
    show_quick(0);
    close_menu();
    if (dragging != 0 || switching >= 0) {
        return;
    }
    if (y < BAR_H) {
        struct item items[ITEMS_MAX];
        const int i = item_at(x, y);
        (void)bar_items(items);
        if (i > 0) {
            open_menu(title, 3, stack[items[i].window], x, BAR_H);
        }
        return;
    }
    const int i = window_at(x, y);
    if (i < 0) {
        const int on = shortcut_at(x, y);
        select_shortcut(on);
        open_menu(on >= 0 ? icon : desktop, on >= 0 ? 1 : 6, NULL, x, y);
        return;
    }
    struct window *w = stack[i];
    if (w != front()) {
        to_front(i);
    }
    if (y < w->y + TITLE_H) {
        open_menu(title, 3, w, x, y);
    } else if (!w->picture && !w->ended) {
        open_menu(terminal, 2, w, x, y);
    }
}

static void quick_click(int x, int y)
{
    switch (is_in(quick_place(), x, y) ? quick_at(x, y) : QUICK_END) {
    case QUICK_DARK:
        choose_look(!dark, wallpaper_kind);
        break;
    case QUICK_THEME:
        choose_look(dark, (wallpaper_kind + 1) % AURORA_THEMES);
        break;
    case QUICK_LOCK:
        lock();
        break;
    case QUICK_SETTINGS:
        show_quick(0);
        run_app(app_named("settings"));
        break;
    case QUICK_CLEAR:
        note_count = 0;
        quick_changed();
        break;
    case QUICK_END:
        show_quick(0);
        break;
    default:
        break;
    }
}

static int handle_key(int key);

static int open_app(const struct app *app)
{
    show_start(0);
    run_app(app);
    return 1;
}

/* 0: leave. */
static int start_key(int key)
{
    if (key == 27) {
        show_start(0);
        return 1;
    }
    if (key == '\n' || key == '\r') {
        return found_count == 0 ? 1 : open_app(&apps[found[chosen]]);
    }
    const int by = key == KEY_CODE_LEFT    ? -1
                   : key == KEY_CODE_RIGHT ? 1
                   : key == KEY_CODE_UP    ? -COLUMNS_IN
                   : key == KEY_CODE_DOWN  ? COLUMNS_IN
                                           : 0;
    if (by != 0) {
        chosen = chosen + by >= 0 && chosen + by < found_count ? chosen + by : chosen;
    } else if (key == '\b' && searched_length > 0) {
        searched[--searched_length] = '\0';
        find_apps();
    } else if (key >= ' ' && key < 127 && searched_length + 1 < sizeof searched) {
        searched[searched_length++] = (char)key;
        searched[searched_length] = '\0';
        find_apps();
    }
    menu_changed();
    return 1;
}

/* A click while Start is open, not on the bar. 0: leave. */
static int start_click(int x, int y)
{
    const int thing = thing_at(x, y);
    if (thing >= 20 && thing < 20 + found_count) {
        return open_app(&apps[found[thing - 20]]);
    }
    switch (thing) {
    case THING_POWER:
        power_open = !power_open;
        menu_changed();
        return 1;
    case THING_THEME:
        choose_look(dark, (wallpaper_kind + 1) % AURORA_THEMES);
        return 1;
    case THING_OFF:
    case THING_OFF + 1:
    case THING_OFF + 2:
        show_start(0);
        leave(thing == THING_OFF ? TURN_OFF : thing == THING_OFF + 1 ? RESTART : LEAVE);
        return 1;
    default:
        if (!is_in(menu_place(), x, y)) {
            show_start(0);
        }
        return 1;
    }
}

/* A click on the bar: opens a program, or brings its window to the front. */
static int bar_click(int x, int y)
{
    struct item items[ITEMS_MAX];
    const int i = item_at(x, y);
    (void)bar_items(items);
    if (i != 0) {
        show_start(0);
    }
    if (i >= 0 && items[i].window >= 0) {
        if (stack[items[i].window] != front()) {
            to_front(items[i].window);
        } else if (items[i].count > 1) {
            to_front(items[i].lowest);
        } else {
            minimize(items[i].window);
        }
        return 1;
    }
    show_quick(i < 0 && x >= status_left && !quick_open);
    if (i == 0) {
        show_start(!start_open);
    }
    return 1;
}

/* A key of Alt+Tab's, or any other while it shows the windows. */
static void switch_key(int key)
{
    const int by = key == KEY_CODE_ALT_TAB || key == KEY_CODE_RIGHT       ? 1
                   : key == KEY_CODE_ALT_TAB_BACK || key == KEY_CODE_LEFT ? open_count - 1
                                                                          : 0;
    if (by != 0 && open_count > 0) {
        /* From the desktop, with all minimized, it starts on the first. */
        switching = switching < 0 && front() == NULL ? 0 : (most(switching, 0) + by) % open_count;
        switcher_changed();
    } else if (switching >= 0) {
        switcher_changed();
        const int chosen_window = open_count - 1 - switching;
        switching = -1;
        if (key != 27 && open_count > 0) {
            to_front(chosen_window);
        }
    }
}

static void open_shortcut(int i)
{
    const struct shortcut *s = &shortcuts[i];
    char path[PATH_MAX_LENGTH + 1];
    if (s->name == NULL) {
        leave(s->icon == ICON_RESTART ? RESTART : TURN_OFF);
    } else if (s->argument == NULL && app_named(s->name) != NULL) {
        run_app(app_named(s->name));
    } else if (path_resolve("/bin", s->name, path, sizeof path)) {
        open_program(path, s->argument);
    }
}

static void select_shortcut(int i)
{
    if (i >= 0 && i < SHORTCUTS) {
        selected = i;
        shortcuts_changed();
    }
}

/* A click beside the windows: on a panel, or an icon, which a second one opens. */
static void shortcut_click(int x, int y)
{
    static unsigned long last_time;
    static int last = -1;
    if (is_in(widget_place(0), x, y)) {
        run_app(app_named("calendar"));
        return;
    }
    if (is_in(widget_place(1), x, y)) {
        ask_weather();
        return;
    }
    const int i = shortcut_at(x, y);
    const unsigned long now = time_ms();
    const int twice = i >= 0 && i == last && now - last_time < 500;
    last = twice ? -1 : i;
    last_time = now;
    select_shortcut(i);
    if (twice) {
        open_shortcut(i);
    }
}

/* 0: leave. `typed` can be an arrow or the like with Shift, which only an
 * application is told. */
static int handle_key(int typed)
{
    const int key = typed >= KEY_CODE_SHIFT && typed <= KEY_CODE_SHIFT_LAST
                        ? typed - KEY_CODE_SHIFT + KEY_CODE_UP
                        : typed;
    if (locked) {
        lock_key(key);
        return 1;
    }
    if (menu.choices != NULL) {
        menu_key(key);
        return 1;
    }
    if (quick_open && key != KEY_CODE_SUPER_A) {
        show_quick(0);
        if (key == 27) {
            return 1;
        }
    }
    if (key == KEY_CODE_ALT_TAB || key == KEY_CODE_ALT_TAB_BACK || key == KEY_CODE_ALT_TAB_END ||
        switching >= 0) {
        show_start(0);
        switch_key(key);
        return 1;
    }
    if (key > KEY_CODE_SUPER && key <= KEY_CODE_SUPER_A + 25) {
        show_start(0);
    }
    if (start_open && key != KEY_CODE_SUPER && key != 'Q' - '@') {
        return start_key(key);
    }
    struct window *w = front();
    if ((key < ' ' || key != typed) && w != NULL && w->picture && w->hold &&
        (w->memory->opened & WINDOW_APP) != 0) {
        send_input(w, (struct window_input){.key = typed});
        return 1;
    }
    switch (key) {
    case 'Q' - '@':
        leave(LEAVE);
        return 1;
    case 'T' - '@':
        open_program(program, NULL);
        return 1;
    case KEY_CODE_SUPER_UP:
    case KEY_CODE_SUPER_DOWN:
    case KEY_CODE_SUPER_LEFT:
    case KEY_CODE_SUPER_RIGHT:
        move_place(key);
        return 1;
    case KEY_CODE_SUPER_A:
        show_quick(!quick_open);
        return 1;
    case KEY_CODE_SUPER_A + 'l' - 'a':
        lock();
        return 1;
    case KEY_CODE_SUPER_A + 'd' - 'a':
        show_desktop();
        return 1;
    case KEY_CODE_SUPER_A + 'e' - 'a':
    case 'F' - '@':
        run_app(app_named("files"));
        return 1;
    case 'K' - '@':
        run_app(app_named("calculator"));
        return 1;
    case KEY_CODE_SUPER_A + 'i' - 'a':
    case 'S' - '@':
        run_app(app_named("settings"));
        return 1;
    case KEY_CODE_SUPER:
        show_start(!start_open);
        return 1;
    case 'N' - '@':
        if (open_count > 1) {
            to_front(0);
        }
        return 1;
    case KEY_CODE_ALT_F4:
    case 'W' - '@':
        if (w != NULL) {
            ask_to_close(open_count - 1);
        }
        return 1;
    default:
        if (key > KEY_CODE_SUPER) {
            return 1; /* a chord that means nothing */
        }
        break;
    }
    if (w == NULL) {
        const int by = key == KEY_CODE_DOWN    ? 1
                       : key == KEY_CODE_UP    ? -1
                       : key == KEY_CODE_RIGHT ? slots_down()
                       : key == KEY_CODE_LEFT  ? -slots_down()
                                               : 0;
        if (by != 0) {
            select_shortcut(selected + by);
        } else if (key == '\n' || key == '\r') {
            open_shortcut(selected);
        }
    } else if (w->ended) {
        close_window(open_count - 1);
    } else if (w->picture) {
        send_input(w, (struct window_input){.key = key});
    } else if (key == 'V' - '@') {
        paste_terminal(w);
    } else if (key == 'C' - '@' && !w->hold && w->memory != NULL &&
               *(volatile long *)&w->memory->waiting != 0) {
        w->memory->interrupts++; /* for the shell: the program may read no keys */
    } else if (ready(1ul << w->to) > 0) {
        const char c = (char)key; /* dropped if the program reads nothing */
        write_fd(w->to, &c, 1);
    }
    return 1;
}

static int handle_click(int x, int y)
{
    static const struct window *last; /* whose title was clicked, and when */
    static unsigned long last_time;
    if (locked) {
        if (!asks_password) {
            unlock();
        }
        return 1;
    }
    if (menu.choices != NULL) {
        const int on = menu_at(x, y);
        if (on >= 0) {
            do_choice(menu.choices[on].act);
        } else {
            close_menu();
        }
        return 1;
    }
    if (note_until != 0 && is_in(note_place(), x, y)) {
        hide_note();
        return 1;
    }
    if (switching >= 0) {
        switch_key(27);
    }
    if (y < BAR_H) {
        return bar_click(x, y);
    }
    if (quick_open) {
        quick_click(x, y);
        return 1;
    }
    if (start_open) {
        return start_click(x, y);
    }
    const int i = window_at(x, y);
    if (i < 0) {
        shortcut_click(x, y);
        return 1;
    }
    struct window *w = stack[i];
    const int sides = sides_at(w, x, y), button = sides != 0 ? -1 : button_at(w, x, y);
    if (button == BUTTON_CLOSE) {
        ask_to_close(i);
        return 1;
    }
    if (button == BUTTON_HIDE) {
        minimize(i);
        return 1;
    }
    if (w != front()) {
        to_front(i);
    }
    if (sides != 0) {
        dragging = 2;
        dragged_sides = sides;
        grab_x = x;
        grab_y = y;
        grabbed = (struct rectangle){w->x, w->y, w->w, w->h};
    } else if (button == BUTTON_FILL) {
        put_at(w, w->place == MAXIMIZED ? FREE : MAXIMIZED);
    } else if (y < w->y + TITLE_H) {
        const unsigned long now = time_ms();
        if (last == w && now - last_time < 500) {
            put_at(w, w->place == MAXIMIZED ? FREE : MAXIMIZED);
            last = NULL;
            return 1;
        }
        last = w;
        last_time = now;
        dragging = 1;
        grab_x = x - w->x;
        grab_y = y - w->y;
    }
    return 1;
}

/* The mouse, for the program whose picture is in front and under it. */
static void send_mouse(const struct event *e)
{
    static struct window_input last; /* what it was told */
    static const struct window *over;
    struct window *w = front();
    const struct rectangle in = w == NULL ? (struct rectangle){0, 0, 0, 0} : inside_of(w);
    const int x = pointer_x - in.x, y = pointer_y - in.y;
    const int inside = w != NULL && w->picture && dragging == 0 && !start_open && !quick_open &&
                       menu.choices == NULL && !locked && switching < 0 && pointer_sides == 0 &&
                       x >= 0 && x < least(in.w, WINDOW_WIDTH_MAX) && y >= 0 &&
                       y < least(in.h, WINDOW_HEIGHT_MAX) && pointer_y >= BAR_H;
    if (!inside) {
        if (w != NULL && w == over && w->picture) { /* it left: no button is held there */
            last.buttons = last.wheel = 0;
            last.x = last.y = -1;
            send_input(w, last);
        }
        over = NULL;
        return;
    }
    struct window_input now = {
        .key = WINDOW_MOUSE, .x = x, .y = y, .buttons = (int)e->buttons, .wheel = (int)e->wheel};
    if (e->clicks > 0 && (now.buttons & 1) == 0) { /* down and up since the last look */
        now.buttons |= 1;
        send_input(w, now);
        now.buttons &= ~1;
        send_input(w, now);
    } else if (w != over || now.x != last.x || now.y != last.y || now.buttons != last.buttons ||
               now.wheel != 0) {
        send_input(w, now);
    }
    last = now;
    over = w;
}

/* What the programs wrote. One that ended takes its window along. */
static void read_programs(void)
{
    static char text[4096];
    for (int i = open_count - 1; i >= 0; i--) {
        struct window *w = stack[i];
        if (w->ended || ready(1ul << w->from) <= 0) {
            continue;
        }
        const long got = read(w->from, text, sizeof text);
        if (got <= 0) {
            if (w->hold && !w->picture) {
                end_program(w);
                w->ended = 1;
                window_changed(w);
                bar_changed();
            } else {
                close_window(i);
            }
            continue;
        }
        w->picture =
            w->memory != NULL && __atomic_load_n(&w->memory->opened, __ATOMIC_ACQUIRE) != 0;
        do_request(w);
        put_text(w, text, (size_t)got); /* under the picture, if there is one */
        window_changed(w);
    }
}

/* Whether what is seen at (x, y) is a program's picture. */
static int on_picture(int x, int y)
{
    const int i = menu.choices == NULL && !quick_open && !start_open ? window_at(x, y) : -1;
    return i >= 0 && stack[i]->picture && is_in(inside_of(stack[i]), x, y);
}

int main(int argc, char **argv)
{
    if (argc > 2) {
        print("usage: desk [program]\n");
        return 2;
    }
    if (argc == 2) {
        program = argv[1];
    }
    unsigned long size[2];
    const long error = take_screen_keys(size, CTRL_C_IS_KEY);
    if (error != 0) {
        print_error("desk", "the screen", error);
        return 1;
    }
    width = (int)size[0];
    height = (int)size[1];
    const unsigned long bytes = size[0] * size[1] * sizeof *frame;
    const long memory = mmap(bytes);
    /* A program can have 32 MiB: with a screen past that, touching it all
     * would end this one. */
    if (memory < 0 || bytes > 30ul << 20 || width < WINDOW_W || height < WINDOW_H + BAR_H) {
        give_screen();
        print("desk: the screen is too small, or too large\n");
        return 1;
    }
    frame = (unsigned int *)memory;
    canvas = (struct canvas){.pixels = frame, .width = width, .height = height};
    /* As much again, if that leaves enough for the terminals. */
    const long more = 2 * bytes > 24ul << 20 ? -1 : mmap(bytes);
    wallpaper = more < 0 ? NULL : (unsigned int *)more;
    dark = 1;
    load_look();
    getuser(user_name);
    open_program(program, NULL);
    unsigned long next_look = 0, buttons = 0;
    for (int going = 1; going;) {
        redraw();
        struct event e = {.timeout_ms = 1000};
        for (int i = 0; i < open_count; i++) {
            const int runs = !stack[i]->ended;
            e.fds |= runs ? 1ul << stack[i]->from : 0;
        }
        e.fds |= weather_from >= 0 ? 1ul << weather_from : 0;
        if (wait_event(&e) < 0) {
            while (open_count > 0) {
                close_window(open_count - 1);
            }
            return 1; /* the screen was taken away: what started this ended */
        }
        read_programs();
        look_at_weather();
        if (!locked) {
            move_pointer((int)e.x, (int)e.y, hover((int)e.x, (int)e.y));
        }
        if ((e.buttons & ~buttons & 2) != 0 && !locked && !on_picture(pointer_x, pointer_y)) {
            right_click(pointer_x, pointer_y);
        }
        buttons = e.buttons;
        if (note_until != 0 && time_ms() >= note_until) {
            hide_note();
        }
        if (e.clicks > 0) {
            going = handle_click(pointer_x, pointer_y);
        }
        if (dragging != 0 && front() != NULL) {
            drag(pointer_x, pointer_y);
        }
        if ((e.buttons & 1) == 0) {
            drop();
        }
        if (going) {
            send_mouse(&e);
        }
        if (e.key >= 0 && going) {
            going = handle_key((int)e.key);
        }
        if (time_ms() >= next_look) {
            next_look = time_ms() + 1000;
            look_at_system();
            tell_all(WINDOW_TICK);
        }
        if (leaving != STAY) {
            close_the_deaf();
            if (open_count == 0 && leaving == LEAVE) {
                going = 0;
            } else if (open_count == 0) {
                power(leaving == RESTART);
                leaving = STAY; /* it was refused */
            }
        }
    }
    while (open_count > 0) {
        close_window(open_count - 1);
    }
    end_weather();
    give_screen();
    print("desk: ");
    print_number((unsigned long)terminals_made);
    print(terminals_made == 1 ? " program was open\n" : " programs were open\n");
    return 0;
}
