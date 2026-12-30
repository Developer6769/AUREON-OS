/*
 * user/system/desk.c - Windows in user space.
 *
 *   desk [program]   terminals, each running a program (/bin/sh if none is
 *                    named), the files, a calculator and the system's state
 *
 * Everything here runs in ring 3: it takes the screen, draws every pixel in
 * memory of its own and hands the kernel the rectangles that changed, and
 * waits in one place for a key, the mouse or the output of a program. The
 * kernel's own desktop (kernel/ui/desktop.c) is what this is to replace.
 *
 * The bar at the bottom has Start, the programs and what is open, the network
 * and the clock. Start (the key with the logo, too) finds programs by name.
 *
 * Ctrl+T a terminal, Ctrl+F the files, Ctrl+K the calculator, Ctrl+S the
 * system, Ctrl+N the next window, Ctrl+W closes this one, Ctrl+Q leaves. A
 * title bar moves its window, an edge resizes it; dropped at the screen's edge
 * it takes that half, that quarter, or all of it, as with Super and an arrow.
 * Alt+Tab chooses a window, Alt+F4 closes one, Super+D shows the desktop, Super+E
 * the files. Other keys go to the program in front. Ctrl+C ends desk itself,
 * whatever it is doing.
 *
 * It prints the window in front, when that changes, for the tests: the text is
 * on the console when desk has ended.
 */
#include "aureon.h"
#include "canvas.h"
#include "icons.h"
#include "lib/fs/path.h"
#include "lib/text/expr.h"
#include "lib/text/key_codes.h"
#include "wallpaper.h"
#include "window.h"

#define CELL_W      9 /* a terminal's character */
#define CELL_H      18
#define COLUMNS     82 /* of a new window */
#define ROWS        22
#define COLUMNS_MAX 214 /* a larger window has an empty edge */
#define ROWS_MAX    56
#define BAR_H       48
#define TITLE_H     34
#define BUTTON_W    46  /* minimize, maximize and close, in the title */
#define GRIP        5   /* an edge is this wide, to each side, for the mouse */
#define SMALL_W     330 /* no window is smaller */
#define SMALL_H     180
#define EDGE        1
#define PADDING     3 /* left of a window's text */
#define RADIUS      8
#define SHADOW      28 /* how far a window's reaches, */
#define SHADOW_Y    8  /* and how much lower it is */
#define WINDOW_W    (WINDOW_WIDTH + 2 * EDGE)
#define WINDOW_H    (WINDOW_HEIGHT + TITLE_H + EDGE)
_Static_assert(WINDOW_WIDTH == COLUMNS * CELL_W + 2 * PADDING && WINDOW_HEIGHT == ROWS * CELL_H,
               "a window's text fills it, as a program's picture does");
#define TERMINALS_MAX 3 /* each takes 2 of the 8 descriptors, and 2 more to start */
#define WINDOWS_MAX   (TERMINALS_MAX + 3) /* and one of each other kind */
#define POINTER_W     15
#define POINTER_H     17

#define COLOR_WHITE   0xffffffu
#define TERMINAL_TEXT 0xd0d0d0u /* a terminal is dark on every desktop */
#define TERMINAL_BODY 0x0c0c0cu

/* The colors of a window's text that depend on the theme: past all others. */
enum { TEXT = 1 << 24, STRONG, LINK, NOTE };

static const struct theme {
    unsigned int bar, title, body, border, button, text, dim, link, note;
    unsigned int menu, hover; /* Start; what the pointer is on */
    int shadow;
} themes[] = {
    {0xeaf1fa, 0xf3f3f3, 0xffffff, 0xb9c2cf, 0xfbfdff, 0x1b1b1b, 0x5f6368, 0x005fb8, 0x8a5a00,
     0xf4f7fc, 0xd6e3f5, 70},
    {0x1a2030, 0x202020, 0x191919, 0x454a54, 0x2c3446, 0xf5f5f5, 0xa0a4ac, 0x60c0ff, 0xf5d56e,
     0x232a3a, 0x36415a, 130},
};
static int dark; /* which of them */

static const struct text_style interface = {&font_ui, 14 * 64};
static const struct text_style fixed = {&font_mono, 983}; /* CELL_W by CELL_H */

enum kind { TERMINAL, FILES, CALCULATOR, SYSTEM };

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
    enum kind kind;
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
    static const char *const names[] = {"", "Files", "Calculator", "System"};
    const char digit[2] = {(char)('0' + w->number % 10), '\0'};
    size_t n = add(out, 0, size, w->kind == TERMINAL ? w->name : names[w->kind]);
    if (w->kind == TERMINAL) {
        n = add(out, n, size, " ");
        n = add(out, n, size, digit);
        add(out, n, size, w->ended ? " ended - any key closes it" : "");
    }
}

static unsigned int text_color(unsigned int color)
{
    const struct theme *t = &themes[dark];
    return color == TEXT     ? t->text
           : color == STRONG ? t->text
           : color == LINK   ? t->link
           : color == NOTE   ? t->note
                             : color;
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
    canvas_fill(&canvas, left, top, in.w, in.h,
                w->kind == TERMINAL ? TERMINAL_BODY : themes[dark].body);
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
                            w->text[row][column], text_color(w->colors[row][column]));
            }
        }
    }
    if ((w->kind == TERMINAL || w->kind == CALCULATOR) && front) {
        canvas_fill(&canvas, left + PADDING + w->column * CELL_W,
                    top + w->row * CELL_H + CELL_H - 2, CELL_W, 2,
                    w->kind == TERMINAL ? COLOR_WHITE : themes[dark].text);
    }
}

static void draw_cross(int x, int y, unsigned int color)
{
    for (int i = 0; i < 10; i++) {
        for (int j = 0; j < 10; j++) {
            const int a = i > j ? i - j : j - i, b = i + j > 9 ? i + j - 9 : 9 - i - j;
            const int off = least(a, b);
            if (off <= 1) {
                canvas_round(&canvas, (struct rectangle){x + i, y + j, 1, 1}, 0, color,
                             off == 0 ? 255 : 60);
            }
        }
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
    const struct rectangle in = inside_of(w);
    return (struct rectangle){in.x + in.w - (BUTTON_CLOSE + 1 - button) * BUTTON_W, w->y + 1,
                              BUTTON_W, TITLE_H - 1};
}

static void draw_title_buttons(const struct window *w, unsigned int color)
{
    for (int button = BUTTON_HIDE; button <= BUTTON_CLOSE; button++) {
        const struct rectangle r = title_button(w, button);
        const int on = hovered == button && hovered_window == w;
        const int x = r.x + BUTTON_W / 2 - 5, y = w->y + TITLE_H / 2 - 5;
        if (on) {
            canvas_fill(&canvas, r.x, r.y, r.w, r.h,
                        button == BUTTON_CLOSE ? 0xc42b1c : themes[dark].hover);
        }
        if (button == BUTTON_CLOSE) {
            draw_cross(x, y, on ? COLOR_WHITE : color);
        } else if (button == BUTTON_HIDE) {
            canvas_fill(&canvas, x, y + 5, 10, 1, color);
        } else {
            const int back = w->place == MAXIMIZED ? 2 : 0; /* two squares: it goes back */
            if (back) {
                canvas_fill(&canvas, x + 2, y, 8, 1, color);
                canvas_fill(&canvas, x + 9, y, 1, 8, color);
            }
            canvas_fill(&canvas, x, y + back, 10 - back, 1, color);
            canvas_fill(&canvas, x, y + 9, 10 - back, 1, color);
            canvas_fill(&canvas, x, y + back, 1, 10 - back, color);
            canvas_fill(&canvas, x + 9 - back, y + back, 1, 10 - back, color);
        }
    }
}

static void draw_window(const struct window *w, int front)
{
    const struct theme *t = &themes[dark];
    const struct rectangle all = {w->x, w->y, w->w, w->h};
    if (w->place != MAXIMIZED) {
        canvas_shadow(&canvas, (struct rectangle){all.x, all.y + SHADOW_Y, all.w, all.h}, SHADOW,
                      front ? t->shadow : t->shadow / 2);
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
    canvas_fill(&canvas, all.x, all.y, all.w, all.h, t->border);
    const struct rectangle in = inside_of(w);
    canvas_fill(&canvas, in.x, all.y + (in.x - all.x), in.w, TITLE_H - (in.x - all.x), t->title);
    char title[COLUMNS];
    title_of(w, title, sizeof title);
    canvas_text(&canvas, interface, all.x + 14, all.y + 8, all.w - 3 * BUTTON_W - 20, title,
                front ? t->text : t->dim);
    draw_title_buttons(w, front ? t->text : t->dim);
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
                *to = canvas_mix(behind[i][row][column], canvas_mix(t->border, *to, deep), in);
            }
        }
    }
}

static void draw_background(void)
{
    const struct rectangle r = canvas.clip;
    if (wallpaper == NULL) {
        canvas_fill(&canvas, r.x, r.y, r.w, r.h, dark ? 0x10254f : 0xbcd9f7);
        return;
    }
    for (int y = r.y; y < r.y + r.h; y++) {
        for (int x = r.x; x < r.x + r.w; x++) {
            frame[(long)y * width + x] = wallpaper[(long)y * width + x];
        }
    }
}

/* ---- The bar ------------------------------------------------------------------- */

#define ITEM_W    44
#define ITEMS_MAX (5 + TERMINALS_MAX)
#define CLOCK_W   92

/* What is on the bar's middle: Start, a program of desk's own, or the window of
 * another one. */
struct item {
    enum icon icon;
    int window; /* in the stack, the highest of its windows; -1: none is open */
    char letter;
    int count; /* of its windows */
    int lowest;
};

static int start_open;
static char clock_text[2][12] = {"", ""}; /* the time, the date */
static int connected;

static enum icon icon_of(const struct window *w)
{
    return w->kind == FILES                ? ICON_FILES
           : w->kind == CALCULATOR         ? ICON_CALCULATOR
           : w->kind == SYSTEM             ? ICON_SYSTEM
           : strcmp(w->name, "sh") == 0    ? ICON_TERMINAL
           : strcmp(w->name, "paint") == 0 ? ICON_PAINT
                                           : ICON_PROGRAM;
}

static int bar_items(struct item items[ITEMS_MAX])
{
    static const enum icon icons[] = {ICON_START, ICON_FILES, ICON_TERMINAL, ICON_CALCULATOR,
                                      ICON_SYSTEM};
    int count = 0;
    for (; count < 5; count++) {
        items[count] = (struct item){icons[count], -1, ' ', 0, -1};
    }
    for (int i = 0; i < open_count; i++) {
        const enum icon icon = icon_of(stack[i]);
        if (icon != ICON_PAINT && icon != ICON_PROGRAM) {
            for (int k = 1; k < 5; k++) {
                if (items[k].icon == icon) {
                    items[k].window = i;
                    items[k].lowest = items[k].count++ == 0 ? i : items[k].lowest;
                }
            }
        }
    }
    /* In the order of the windows' places, which does not change. */
    for (int k = 0; k < WINDOWS_MAX; k++) {
        for (int i = 0; i < open_count; i++) {
            if (stack[i] == &windows[k] &&
                (icon_of(stack[i]) == ICON_PAINT || icon_of(stack[i]) == ICON_PROGRAM)) {
                items[count++] = (struct item){icon_of(stack[i]), i, stack[i]->name[0], 1, i};
            }
        }
    }
    return count;
}

static int bar_left(int count)
{
    return (width - count * ITEM_W) / 2;
}

/* The bar's item at (x, y); -1: none. */
static int item_at(int x, int y)
{
    struct item items[ITEMS_MAX];
    const int count = bar_items(items), left = bar_left(count);
    return y < height - BAR_H || x < left || x >= left + count * ITEM_W ? -1 : (x - left) / ITEM_W;
}

static void draw_bar(void)
{
    const struct theme *t = &themes[dark];
    const int top = height - BAR_H;
    if (canvas_common((struct rectangle){0, top, width, BAR_H}, canvas.clip).w == 0) {
        return;
    }
    canvas_fill(&canvas, 0, top, width, BAR_H, t->bar);
    canvas_fill(&canvas, 0, top, width, 1, t->border);
    struct item items[ITEMS_MAX];
    const int count = bar_items(items);
    for (int i = 0; i < count; i++) {
        const int x = bar_left(count) + i * ITEM_W;
        const int in_front =
            i == 0 ? start_open
                   : !start_open && items[i].window >= 0 && stack[items[i].window] == front();
        if (in_front || i == hovered) {
            canvas_round(&canvas, (struct rectangle){x + 2, top + 4, ITEM_W - 4, BAR_H - 8}, 5,
                         in_front ? t->button : t->hover, 255);
        }
        icon_draw(&canvas, items[i].icon, x + 10, top + 11, 24, items[i].letter, t->text);
        if (items[i].window >= 0) {
            const int w = in_front ? 16 : 6;
            canvas_round(&canvas, (struct rectangle){x + (ITEM_W - w) / 2, top + BAR_H - 7, w, 3},
                         1, in_front ? t->link : t->dim, 255);
        }
    }
    for (int i = 0; i < 2; i++) {
        canvas_text(&canvas, small, width - 14 - canvas_text_width(small, clock_text[i]),
                    top + 7 + 17 * i, CLOCK_W, clock_text[i], t->text);
    }
    icon_draw(&canvas, connected ? ICON_NETWORK : ICON_NO_NETWORK, width - CLOCK_W - 26, top + 15,
              18, ' ', t->text);
}

/* The clock and the network, if they changed. */
static void look_at_system(void)
{
    char text[512];
    const long size = read_file("/proc/date", text, sizeof text - 1);
    text[size > 0 ? size : 0] = '\0';
    char now[2][12] = {"", ""};
    if (size >= 19) { /* 2026-12-30 20:15:00 EET */
        copy_string(now[0], text + 11, 6);
        copy_string(now[1], text, 11);
    }
    const long net = read_file("/proc/net", text, sizeof text - 1);
    text[net > 0 ? net : 0] = '\0';
    const int up = contains(text, "address  ") && !contains(text, "address  0.0.0.0");
    if (strcmp(now[0], clock_text[0]) != 0 || strcmp(now[1], clock_text[1]) != 0 ||
        up != connected) {
        copy_string(clock_text[0], now[0], sizeof clock_text[0]);
        copy_string(clock_text[1], now[1], sizeof clock_text[1]);
        connected = up;
        changed(width - CLOCK_W - 40, height - BAR_H, CLOCK_W + 40, BAR_H);
    }
}

/* ---- Start ----------------------------------------------------------------------- */

#define APPS_MAX    64
#define PINNED      5 /* desk's own, and paint: first in `apps` */
#define MENU_W      560
#define MENU_H      470
#define COLUMNS_IN  5
#define CELL_BOX    100
#define FOUND_MAX   (3 * COLUMNS_IN)
#define THING_POWER 100 /* `hovered`: 20 and on, the programs shown; then these */
#define THING_THEME 101
#define THING_OFF   102 /* what the power button shows: off, restart, leave */

static struct app {
    char name[24];
    enum icon icon;
    int key; /* opens one of desk's own; 0: /bin/`name` is run */
} apps[APPS_MAX] = {{"Files", ICON_FILES, 'F' - '@'},
                    {"Terminal", ICON_TERMINAL, 'T' - '@'},
                    {"Calculator", ICON_CALCULATOR, 'K' - '@'},
                    {"System", ICON_SYSTEM, 'S' - '@'},
                    {"paint", ICON_PAINT, 0}};
static int app_count = PINNED;
static char searched[24];
static size_t searched_length;
static int found[FOUND_MAX], found_count, chosen; /* in `apps`; in `found` */
static int power_open;
static char user_name[16];

static struct rectangle menu_place(void)
{
    return (struct rectangle){(width - MENU_W) / 2, height - BAR_H - MENU_H - 12, MENU_W, MENU_H};
}

static void menu_changed(void)
{
    const struct rectangle m = menu_place();
    changed(m.x - SHADOW, m.y - SHADOW, m.w + 2 * SHADOW, m.h + 2 * SHADOW + BAR_H);
}

static char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
}

static int matches(const char *name)
{
    for (; *name != '\0' || searched_length == 0; name++) {
        size_t i = 0;
        while (i < searched_length && lower(name[i]) == lower(searched[i])) {
            i++;
        }
        if (i == searched_length) {
            return 1;
        }
    }
    return 0;
}

static void find_apps(void)
{
    found_count = chosen = 0;
    const int count = searched_length == 0 ? PINNED : app_count;
    for (int i = 0; i < count && found_count < FOUND_MAX; i++) {
        if (matches(apps[i].name)) {
            found[found_count++] = i;
        }
    }
}

/* desk's own programs, then what is in /bin. */
static void read_apps(void)
{
    char name[NAME_SIZE];
    const long dir = open("/bin", OPEN_DIRECTORY);
    app_count = PINNED;
    while (dir >= 0 && app_count < APPS_MAX && readdir(dir, name, sizeof name) > 0) {
        /* Not those that are there already, nor desk itself. */
        if (strcmp(name, "desk") != 0 && strcmp(name, "paint") != 0 && strcmp(name, "sh") != 0 &&
            strlen(name) < sizeof apps[0].name) {
            struct app *app = &apps[app_count++];
            copy_string(app->name, name, sizeof app->name);
            app->icon = ICON_PROGRAM;
            app->key = 0;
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
    const struct theme *t = &themes[dark];
    const struct rectangle m = menu_place();
    canvas_shadow(&canvas, (struct rectangle){m.x, m.y + SHADOW_Y, m.w, m.h}, SHADOW, t->shadow);
    canvas_round(&canvas, m, RADIUS, t->border, 255);
    canvas_round(&canvas, (struct rectangle){m.x + 1, m.y + 1, m.w - 2, m.h - 2}, RADIUS - 1,
                 t->menu, 255);
    /* The search box, with a line below it as it has the keys. */
    const struct rectangle box = {m.x + 30, m.y + 24, m.w - 60, 34};
    canvas_round(&canvas, box, 5, t->link, 255);
    canvas_round(&canvas, (struct rectangle){box.x, box.y, box.w, box.h - 2}, 5, t->button, 255);
    icon_draw(&canvas, ICON_SEARCH, box.x + 10, box.y + 8, 17, ' ', t->dim);
    const int end = canvas_text(&canvas, interface, box.x + 38, box.y + 8, box.w - 50,
                                searched_length == 0 ? "Type to search" : searched,
                                searched_length == 0 ? t->dim : t->text);
    canvas_fill(&canvas, searched_length == 0 ? box.x + 36 : end + 1, box.y + 8, 1, 18, t->text);
    canvas_text(&canvas, bold, m.x + 36, m.y + 76, 300,
                searched_length == 0 ? "Programs"
                : found_count == 0   ? "Nothing found"
                                     : "Found",
                t->text);
    for (int i = 0; i < found_count; i++) {
        const struct rectangle r = app_place(i);
        const struct app *app = &apps[found[i]];
        if (i == chosen || hovered == 20 + i) {
            canvas_round(&canvas, (struct rectangle){r.x + 3, r.y + 3, r.w - 6, r.h - 6}, 5,
                         hovered == 20 + i ? t->hover : t->button, 255);
        }
        icon_draw(&canvas, app->icon, r.x + (r.w - 36) / 2, r.y + 16, 36, app->name[0], t->text);
        const int w = least(canvas_text_width(small, app->name), r.w - 10);
        canvas_text(&canvas, small, r.x + (r.w - w) / 2, r.y + 62, r.w - 10, app->name, t->text);
    }
    if (searched_length == 0) {
        canvas_text(&canvas, interface, m.x + 36, app_place(COLUMNS_IN).y + 12, m.w - 72,
                    "The other programs in /bin are found by name.", t->dim);
    }
    canvas_fill(&canvas, m.x + 1, m.y + m.h - 60, m.w - 2, 1, t->border);
    canvas_text(&canvas, interface, m.x + 36, m.y + m.h - 40, 200, user_name, t->text);
    for (int thing = THING_POWER; thing <= THING_THEME; thing++) {
        const struct rectangle r = button_place(thing);
        if (hovered == thing) {
            canvas_round(&canvas, r, 5, t->hover, 255);
        }
        icon_draw(&canvas, thing == THING_POWER ? ICON_POWER : ICON_THEME, r.x + 9, r.y + 9, 18,
                  ' ', t->text);
    }
    if (power_open) {
        static const char *const labels[] = {"Shut down", "Restart", "Leave the desktop"};
        const struct rectangle first = button_place(THING_OFF);
        const struct rectangle all = {first.x - 5, first.y - 5, first.w + 10, 126};
        canvas_shadow(&canvas, all, SHADOW / 2, t->shadow);
        canvas_round(&canvas, all, RADIUS, t->border, 255);
        canvas_round(&canvas, (struct rectangle){all.x + 1, all.y + 1, all.w - 2, all.h - 2},
                     RADIUS - 1, t->menu, 255);
        for (int i = 0; i < 3; i++) {
            const struct rectangle r = button_place(THING_OFF + i);
            if (hovered == THING_OFF + i) {
                canvas_round(&canvas, r, 5, t->hover, 255);
            }
            canvas_text(&canvas, interface, r.x + 12, r.y + 9, r.w - 20, labels[i], t->text);
        }
    }
}

/* ---- Places at the screen's edges, and Alt+Tab ----------------------------------- */

static enum place target;  /* where the window being dragged goes if it is dropped */
static int dragging;       /* the front window: 1 by its title, 2 by its edges */
static int switching = -1; /* the window Alt+Tab is on: from the front one, 0 */

static struct rectangle place_of(enum place place)
{
    const int w = width / 2, h = (height - BAR_H) / 2;
    const int right = place == RIGHT_HALF || place == TOP_RIGHT || place == LOW_RIGHT;
    const int low = place == LOW_LEFT || place == LOW_RIGHT;
    const int half = place == LEFT_HALF || place == RIGHT_HALF;
    if (place == MAXIMIZED) {
        return (struct rectangle){0, 0, width, height - BAR_H};
    }
    return (struct rectangle){right ? w : 0, low ? h : 0, right ? width - w : w,
                              half || low ? height - BAR_H - (low ? h : 0) : h};
}

static void draw_target(void)
{
    if (target != FREE) {
        const struct rectangle r = place_of(target);
        canvas_round(&canvas, (struct rectangle){r.x + 6, r.y + 6, r.w - 12, r.h - 12}, RADIUS,
                     themes[dark].link, 90);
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
    const struct theme *t = &themes[dark];
    const struct rectangle r = switcher_place();
    const int tile = (r.w - 20) / open_count;
    canvas_shadow(&canvas, r, SHADOW, t->shadow);
    canvas_round(&canvas, r, RADIUS, t->border, 255);
    canvas_round(&canvas, (struct rectangle){r.x + 1, r.y + 1, r.w - 2, r.h - 2}, RADIUS - 1,
                 t->menu, 255);
    for (int i = 0; i < open_count; i++) {
        const struct window *w = stack[open_count - 1 - i];
        const int x = r.x + 10 + i * tile;
        if (i == switching) {
            canvas_round(&canvas, (struct rectangle){x + 3, r.y + 10, tile - 6, 110}, 6, t->link,
                         255);
            canvas_round(&canvas, (struct rectangle){x + 5, r.y + 12, tile - 10, 106}, 5, t->button,
                         255);
        }
        char title[COLUMNS];
        title_of(w, title, sizeof title);
        icon_draw(&canvas, icon_of(w), x + (tile - 48) / 2, r.y + 24, 48, w->name[0], t->text);
        const int wide = least(canvas_text_width(small, title), tile - 20);
        canvas_text(&canvas, small, x + (tile - wide) / 2, r.y + 86, tile - 20, title, t->text);
    }
}

/* Say which window is in front, if it was not said yet. */
static void say_front(void)
{
    static char said[COLUMNS];
    char title[COLUMNS] = "the desktop";
    if (start_open) {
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
    if (damage.w == 0) {
        return;
    }
    canvas.clip = damage;
    damage.w = 0;
    /* Nothing is seen under a window that fills the screen. */
    int lowest = 0;
    for (int i = 0; i < open_count; i++) {
        lowest = stack[i]->place == MAXIMIZED && !stack[i]->minimized ? i : lowest;
    }
    if (open_count == 0 || stack[lowest]->place != MAXIMIZED || stack[lowest]->minimized) {
        draw_background();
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
    draw_switcher();
    show(canvas.clip);
    if (canvas_common(pointer_place(), canvas.clip).w != 0) {
        show_pointer();
    }
    say_front();
}

static void set_theme(int to_dark)
{
    dark = to_dark;
    if (wallpaper != NULL) {
        wallpaper_draw(wallpaper, width, height, dark);
    }
    changed(0, 0, width, height);
}

/* ---- A terminal's text --------------------------------------------------------- */

static void clear_cells(struct window *w, int row, int from, int to)
{
    for (int column = from; column < to; column++) {
        w->text[row][column] = ' ';
        w->colors[row][column] = w->kind == TERMINAL ? TERMINAL_TEXT : TEXT;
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
    changed(0, height - BAR_H, width, BAR_H);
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

static struct window *new_window(enum kind kind)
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
    w->kind = kind;
    w->hold = w->ended = 0;
    w->memory = NULL;
    w->picture = 0;
    w->inputs = 0;
    w->number = 0;
    w->color = kind == TERMINAL ? TERMINAL_TEXT : TEXT;
    w->escape = 0;
    w->x = most(least(40 + 100 * step, width - WINDOW_W - 10), 0);
    w->y = most(least(30 + 60 * step, height - BAR_H - WINDOW_H - 10), 0);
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

static void open_terminal(const char *path)
{
    int terminals = 0;
    for (int i = 0; i < open_count; i++) {
        terminals += stack[i]->kind == TERMINAL;
    }
    long in[2], out[2];
    if (terminals == TERMINALS_MAX || pipe(in) != 0) {
        return;
    }
    if (pipe(out) != 0) {
        close(in[0]);
        close(in[1]);
        return;
    }
    char *const args[] = {(char *)path, NULL};
    /* To draw in; a shell lends it to what it starts. Without memory for it
     * the program still runs, with its text. */
    const long memory = share(sizeof(struct window_memory));
    const struct spawn_share s = {{environ, in[0], out[1]}, (void *)memory};
    if (memory >= 0) {
        ((struct window_memory *)memory)->width = WINDOW_WIDTH;
        ((struct window_memory *)memory)->height = WINDOW_HEIGHT;
    }
    const long id = memory < 0 ? spawn_io(path, args, &s.io) : spawn_shared(path, args, &s);
    close(in[0]); /* the child has these: its end is then the pipes' */
    close(out[1]);
    struct window *w = id < 0 ? NULL : new_window(TERMINAL);
    if (w == NULL) {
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
    hovered_window = NULL;
    dragging = 0;
    target = FREE;
    if (switching >= 0) {
        changed(0, 0, width, height); /* fewer of them */
        switching = -1;
    }
    window_changed(stack[i]);
    struct window *w = unstack(i);
    if (w->kind == TERMINAL && !w->ended) {
        end_program(w);
    }
    w->open = 0;
    if (front() != NULL) {
        window_changed(front());
    }
    bar_changed();
}

static void fill_system(struct window *w)
{
    static const char *const files[] = {"/proc/version", "/proc/uptime", "/proc/meminfo",
                                        "/proc/threads"};
    static char text[2048];
    clear_window(w);
    for (size_t i = 0; i < sizeof files / sizeof files[0]; i++) {
        const long size = read_file(files[i], text, sizeof text);
        /* As many lines as there is room for, without scrolling. */
        for (long at = 0; at < size && w->row + 1 < w->rows; at++) {
            if (text[at] == '\n' || w->column + 1 < w->columns) {
                put(w, text[at]);
            }
        }
        if (w->row + 1 < w->rows) {
            put(w, '\n');
        }
    }
    window_changed(w);
}

/* ---- Files ----------------------------------------------------------------------- */

#define ENTRIES_MAX 256

static char folder[PATH_MAX_LENGTH + 1] = "/";
static char entries[ENTRIES_MAX][NAME_SIZE]; /* "name", or "name/" for a directory */
static int entry_count, selected, top_entry;
static int list_rows = ROWS - 2; /* between the path and the keys */
static int list_columns = COLUMNS;
static char viewed[64 * 1024]; /* the text of the file being looked at */
static long viewed_size = -1;  /* -1: the list is shown */
static long viewed_from;       /* where the first line shown starts */
static char files_message[COLUMNS];
static int deleting; /* the next key says whether to */

static int before(const char *a, const char *b)
{
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return (unsigned char)*a < (unsigned char)*b;
}

static void read_folder(void)
{
    entry_count = 0;
    const long dir = open(folder, OPEN_DIRECTORY);
    if (dir < 0) {
        copy_string(files_message, error_name(dir), sizeof files_message);
        return;
    }
    char name[NAME_SIZE];
    while (entry_count < ENTRIES_MAX && readdir(dir, name, sizeof name) > 0) {
        int at = entry_count++;
        for (; at > 0 && before(name, entries[at - 1]); at--) {
            copy_string(entries[at], entries[at - 1], sizeof entries[at]);
        }
        copy_string(entries[at], name, sizeof entries[at]);
    }
    if (entry_count == ENTRIES_MAX) {
        copy_string(files_message, "There are more: these are 256", sizeof files_message);
    }
    close(dir);
    selected = most(least(selected, entry_count - 1), 0);
}

static void put_line(struct window *w, int row, const char *text, unsigned int color)
{
    for (int column = 0; column < w->columns && text[column] != '\0'; column++) {
        w->text[row][column] = text[column];
        w->colors[row][column] = color;
    }
}

/* Where the line after the one at `at` starts, as the window wraps them. */
static long line_after(long at)
{
    for (int column = 0; at < viewed_size && column < list_columns; column++) {
        if (viewed[at++] == '\n') {
            break;
        }
    }
    return at;
}

static void fill_files(struct window *w)
{
    list_rows = w->rows - 2;
    list_columns = w->columns;
    clear_window(w);
    put_line(w, 0, folder, STRONG);
    const char *keys = "Enter open  Backspace up  Delete";
    if (viewed_size >= 0) {
        keys = "Up, Down, Page Up, Page Down  Backspace back";
        long at = viewed_from;
        for (int row = 1; row <= list_rows; row++) {
            const long end = line_after(at);
            for (int column = 0; at < end; at++, column++) {
                const char c = viewed[at];
                w->text[row][column] = c == '\n' || c == '\r' || c == '\t' ? ' ' : c;
            }
        }
    } else {
        top_entry = least(top_entry, selected);
        top_entry = most(top_entry, selected - list_rows + 1);
        for (int i = top_entry; i < entry_count && i - top_entry < list_rows; i++) {
            const int row = 1 + i - top_entry;
            const int is_directory = entries[i][strlen(entries[i]) - 1] == '/';
            w->text[row][0] = i == selected ? '>' : ' ';
            const char *line = entries[i];
            for (int column = 0; line[column] != '\0' && column + 2 < w->columns; column++) {
                w->text[row][column + 2] = line[column];
                w->colors[row][column + 2] = is_directory ? LINK : i == selected ? STRONG : TEXT;
            }
        }
    }
    put_line(w, w->rows - 1, files_message[0] != '\0' ? files_message : keys, NOTE);
    window_changed(w);
}

/* The selected entry's path; 0 if there is none, or it is too long. */
static int selected_path(char out[PATH_MAX_LENGTH + 1])
{
    return entry_count > 0 && path_resolve(folder, entries[selected], out, PATH_MAX_LENGTH + 1);
}

static void open_folder(const char *path)
{
    copy_string(folder, path, sizeof folder);
    selected = top_entry = 0;
    read_folder();
}

static void open_entry(void)
{
    char path[PATH_MAX_LENGTH + 1];
    if (!selected_path(path)) {
        return;
    }
    if (entries[selected][strlen(entries[selected]) - 1] == '/') {
        open_folder(path);
        return;
    }
    const long file = open(path, OPEN_READ);
    long size = file < 0 ? file : 0, got = 0;
    while (file >= 0 && size < (long)sizeof viewed &&
           (got = read(file, viewed + size, sizeof viewed - (size_t)size)) > 0) {
        size += got;
    }
    if (file >= 0) {
        close(file);
    }
    if (size < 0 || got < 0) {
        copy_string(files_message, error_name(size < 0 ? size : got), sizeof files_message);
    } else if (size >= 4 && viewed[0] == 0x7f && viewed[1] == 'E' && viewed[2] == 'L' &&
               viewed[3] == 'F') {
        open_terminal(path);
    } else {
        viewed_size = size;
        viewed_from = 0;
        if (size == (long)sizeof viewed) {
            copy_string(files_message, "Only its first 64 KiB", sizeof files_message);
        }
    }
}

static void go_up(void)
{
    char from[PATH_MAX_LENGTH + 1], up[PATH_MAX_LENGTH + 1];
    copy_string(from, folder, sizeof from);
    if (!path_resolve(folder, "..", up, sizeof up)) {
        return;
    }
    open_folder(up);
    for (int i = 0; i < entry_count; i++) { /* stay on where it came from */
        char path[PATH_MAX_LENGTH + 1];
        if (path_resolve(folder, entries[i], path, sizeof path) && strcmp(path, from) == 0) {
            selected = i;
        }
    }
}

static void view_key(int key)
{
    int lines = key == KEY_CODE_DOWN ? 1 : key == KEY_CODE_PAGE_DOWN ? list_rows - 1 : 0;
    for (; lines > 0 && line_after(viewed_from) < viewed_size; lines--) {
        viewed_from = line_after(viewed_from);
    }
    lines = key == KEY_CODE_UP ? 1 : key == KEY_CODE_PAGE_UP ? list_rows - 1 : 0;
    if (lines > 0) { /* wrapped lines are only known from the start on */
        static long starts[ROWS_MAX];
        int count = 0;
        for (long at = 0; at < viewed_from; at = line_after(at)) {
            starts[count++ % ROWS_MAX] = at;
        }
        viewed_from = count == 0 ? 0 : starts[most(count - lines, 0) % ROWS_MAX];
    }
    if (key == '\b' || key == 27) {
        viewed_size = -1;
    }
}

static void files_key(struct window *w, int key)
{
    char path[PATH_MAX_LENGTH + 1];
    files_message[0] = '\0';
    if (deleting) {
        deleting = 0;
        if ((key == 'y' || key == 'Y') && selected_path(path)) {
            const long error = remove(path);
            read_folder();
            copy_string(files_message, error == 0 ? "Deleted" : error_name(error),
                        sizeof files_message);
        }
    } else if (viewed_size >= 0) {
        view_key(key);
    } else if (key == KEY_CODE_UP || key == KEY_CODE_DOWN || key == KEY_CODE_PAGE_UP ||
               key == KEY_CODE_PAGE_DOWN) {
        const int by = key == KEY_CODE_UP        ? -1
                       : key == KEY_CODE_DOWN    ? 1
                       : key == KEY_CODE_PAGE_UP ? -list_rows
                                                 : list_rows;
        selected = most(least(selected + by, entry_count - 1), 0);
    } else if (key == '\n' || key == '\r') {
        open_entry();
    } else if (key == '\b') {
        go_up();
    } else if (key == KEY_CODE_DELETE && selected_path(path)) {
        deleting = 1;
        const size_t n = add(files_message, 0, 45, "Delete ");
        add(files_message, add(files_message, n, 45, entries[selected]), sizeof files_message,
            "?  Y: yes");
    }
    fill_files(w);
}

/* A click on a row chooses its entry; on the chosen one, opens it. */
static void files_click(struct window *w, int row)
{
    const int i = top_entry + row - 1;
    if (viewed_size >= 0 || deleting || row < 1 || row > list_rows || i >= entry_count) {
        return;
    }
    files_message[0] = '\0';
    if (i == selected) {
        open_entry();
    } else {
        selected = i;
    }
    fill_files(w);
}

/* ---- The calculator ------------------------------------------------------------------ */

static char typed[COLUMNS - 2];
static size_t typed_length;

static void put_string(struct window *w, const char *text)
{
    put_text(w, text, strlen(text));
}

static void put_signed(struct window *w, long long value)
{
    char digits[24];
    size_t at = sizeof digits;
    unsigned long long left = value < 0 ? 0 - (unsigned long long)value : (unsigned long long)value;
    digits[--at] = '\0';
    do {
        digits[--at] = (char)('0' + left % 10);
        left /= 10;
    } while (left != 0);
    if (value < 0) {
        digits[--at] = '-';
    }
    put_string(w, digits + at);
}

static void calculate(struct window *w)
{
    const struct expr_result r = expr_evaluate(typed);
    put(w, '\n');
    if (r.error == EXPR_OK) {
        put_string(w, "= ");
        put_signed(w, r.value);
    } else {
        put_string(w, expr_error_name(r.error));
    }
    put_string(w, "\n> ");
}

static void calculator_key(struct window *w, int key)
{
    if ((key == '\n' || key == '\r') && typed_length > 0) {
        calculate(w);
        typed[typed_length = 0] = '\0';
    } else if (key == '\b' && typed_length > 0) {
        typed[--typed_length] = '\0';
        put_string(w, "\b \b");
    } else if (key >= ' ' && key < 127 && typed_length + 2 < sizeof typed) {
        typed[typed_length++] = (char)key;
        typed[typed_length] = '\0';
        put(w, (char)key);
    }
    window_changed(w);
}

/* The one window of a kind that is not a terminal. */
static void open_single(enum kind kind)
{
    for (int i = 0; i < open_count; i++) {
        if (stack[i]->kind == kind) {
            to_front(i);
            return;
        }
    }
    struct window *w = new_window(kind);
    if (w == NULL) {
        return;
    }
    if (kind == SYSTEM) {
        fill_system(w);
    } else if (kind == FILES) {
        viewed_size = -1;
        deleting = 0;
        files_message[0] = '\0';
        read_folder();
        fill_files(w);
    } else {
        typed[typed_length = 0] = '\0';
        put_string(w, "+ - * / % ( ), whole numbers, 0x and 0b\n> ");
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
    if (w->kind == FILES) {
        fill_files(w);
    } else if (w->kind == SYSTEM) {
        fill_system(w);
    }
    if (w->memory != NULL) {
        const struct rectangle in = inside_of(w);
        w->memory->width = least(in.w, WINDOW_WIDTH_MAX);
        w->memory->height = least(in.h, WINDOW_HEIGHT_MAX);
        if (w->picture) {
            send_input(w, (struct window_input){.key = WINDOW_RESIZED});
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
        return y < corner                    ? (right ? TOP_RIGHT : TOP_LEFT)
               : y > height - BAR_H - corner ? (right ? LOW_RIGHT : LOW_LEFT)
                                             : (right ? RIGHT_HALF : LEFT_HALF);
    }
    return y <= 2 ? MAXIMIZED : FREE;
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
                                            least(most(y - grab_y, 0), height - BAR_H - TITLE_H),
                                            w->w, w->h});
        const enum place now = place_at(x, y);
        if (now != target) {
            target = now;
            changed(0, 0, width, height - BAR_H);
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
        r.h = least(most(r.h - dy, SMALL_H), grabbed.y + grabbed.h);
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
        changed(0, 0, width, height - BAR_H);
        put_at(front(), place);
    }
    dragging = 0;
}

/* The window at (x, y), its edges for the mouse too; -1: none. */
static int window_at(int x, int y)
{
    for (int i = open_count - 1; i >= 0 && !stack[i]->minimized && y < height - BAR_H; i--) {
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
    int now = item_at(x, y), sides = 0;
    const struct window *w = NULL;
    if (now < 0 && start_open) {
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
    if ((now >= 0 && now < 20) || (hovered >= 0 && hovered < 20)) {
        bar_changed();
    }
    hovered = now;
    hovered_window = w;
    return sides;
}

/* ---- Input ----------------------------------------------------------------------- */

static int handle_key(int key);

static int open_app(const struct app *app)
{
    show_start(0);
    if (app->key != 0) {
        return handle_key(app->key);
    }
    char path[PATH_MAX_LENGTH + 1];
    if (path_resolve("/bin", app->name, path, sizeof path)) {
        open_terminal(path);
    }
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
        set_theme(!dark);
        return 1;
    case THING_OFF:
    case THING_OFF + 1:
        while (open_count > 0) {
            close_window(open_count - 1);
        }
        power(thing != THING_OFF);
        return 1;
    case THING_OFF + 2:
        return 0;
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
    static const int keys[] = {KEY_CODE_SUPER, 'F' - '@', 'T' - '@', 'K' - '@', 'S' - '@'};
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
    return i < 0 || i >= 5 ? 1 : handle_key(keys[i]);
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

/* 0: leave. */
static int handle_key(int key)
{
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
    switch (key) {
    case 'Q' - '@':
        return 0;
    case 'T' - '@':
        open_terminal(program);
        return 1;
    case KEY_CODE_SUPER_UP:
    case KEY_CODE_SUPER_DOWN:
    case KEY_CODE_SUPER_LEFT:
    case KEY_CODE_SUPER_RIGHT:
        move_place(key);
        return 1;
    case KEY_CODE_SUPER_A + 'd' - 'a':
        show_desktop();
        return 1;
    case KEY_CODE_SUPER_A + 'e' - 'a':
    case 'F' - '@':
        open_single(FILES);
        return 1;
    case 'K' - '@':
        open_single(CALCULATOR);
        return 1;
    case 'S' - '@':
        open_single(SYSTEM);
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
        if (front() != NULL) {
            close_window(open_count - 1);
        }
        return 1;
    default:
        if (key > KEY_CODE_SUPER) {
            return 1; /* a chord that means nothing */
        }
        break;
    }
    struct window *w = front();
    if (w != NULL && w->ended) {
        close_window(open_count - 1);
    } else if (w != NULL && w->kind == FILES) {
        files_key(w, key);
    } else if (w != NULL && w->kind == CALCULATOR) {
        calculator_key(w, key);
    } else if (w != NULL && w->picture) {
        send_input(w, (struct window_input){.key = key});
    } else if (w != NULL && w->kind == TERMINAL && ready(1ul << w->to) > 0) {
        const char c = (char)key; /* dropped if the program reads nothing */
        write_fd(w->to, &c, 1);
    }
    return 1;
}

static int handle_click(int x, int y)
{
    static const struct window *last; /* whose title was clicked, and when */
    static unsigned long last_time;
    if (switching >= 0) {
        switch_key(27);
    }
    if (y >= height - BAR_H) {
        return bar_click(x, y);
    }
    if (start_open) {
        return start_click(x, y);
    }
    const int i = window_at(x, y);
    if (i < 0) {
        return 1;
    }
    struct window *w = stack[i];
    const int sides = sides_at(w, x, y), button = sides != 0 ? -1 : button_at(w, x, y);
    if (button == BUTTON_CLOSE) {
        close_window(i);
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
    } else if (w->kind == FILES) {
        files_click(w, (y - w->y - TITLE_H) / CELL_H);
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
    const int inside = w != NULL && w->picture && dragging == 0 && !start_open && switching < 0 &&
                       pointer_sides == 0 && x >= 0 && x < least(in.w, WINDOW_WIDTH_MAX) &&
                       y >= 0 && y < least(in.h, WINDOW_HEIGHT_MAX) && pointer_y < height - BAR_H;
    if (!inside) {
        if (w != NULL && w == over && w->picture) { /* it left: no button is held there */
            last.buttons = 0;
            send_input(w, last);
        }
        over = NULL;
        return;
    }
    struct window_input now = {.key = WINDOW_MOUSE, .x = x, .y = y, .buttons = (int)e->buttons};
    if (e->clicks > 0 && (now.buttons & 1) == 0) { /* down and up since the last look */
        now.buttons |= 1;
        send_input(w, now);
        now.buttons &= ~1;
        send_input(w, now);
    } else if (w != over || now.x != last.x || now.y != last.y || now.buttons != last.buttons) {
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
        if (w->kind != TERMINAL || w->ended || ready(1ul << w->from) <= 0) {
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
        put_text(w, text, (size_t)got); /* under the picture, if there is one */
        window_changed(w);
    }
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
    const long error = take_screen(size);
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
    set_theme(1);
    getuser(user_name);
    getcwd(folder, sizeof folder); /* the files window starts there */
    open_terminal(program);
    unsigned long next_look = 0;
    for (int going = 1; going;) {
        redraw();
        struct event e = {.timeout_ms = 2000};
        for (int i = 0; i < open_count; i++) {
            const int runs = stack[i]->kind == TERMINAL && !stack[i]->ended;
            e.fds |= runs ? 1ul << stack[i]->from : 0;
        }
        if (wait_event(&e) < 0) {
            while (open_count > 0) {
                close_window(open_count - 1);
            }
            return 1; /* the screen was taken away: what started this ended */
        }
        read_programs();
        move_pointer((int)e.x, (int)e.y, hover((int)e.x, (int)e.y));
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
            next_look = time_ms() + 2000;
            look_at_system();
            for (int i = 0; i < open_count; i++) {
                if (stack[i]->kind == SYSTEM) {
                    fill_system(stack[i]);
                }
            }
        }
    }
    while (open_count > 0) {
        close_window(open_count - 1);
    }
    give_screen();
    print("desk: ");
    print_number((unsigned long)terminals_made);
    print(terminals_made == 1 ? " terminal was open\n" : " terminals were open\n");
    return 0;
}
