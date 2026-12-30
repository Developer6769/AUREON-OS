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
 * title bar moves its window, the cross in it closes it. Other keys go to the
 * program in front. Ctrl+C ends desk itself, whatever it is doing.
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

#define CELL_W   9 /* a terminal's character */
#define CELL_H   18
#define COLUMNS  82
#define ROWS     22
#define BAR_H    48
#define TITLE_H  34
#define CLOSE_W  46
#define EDGE     1
#define PADDING  3 /* left of a window's text */
#define RADIUS   8
#define SHADOW   28 /* how far a window's reaches, */
#define SHADOW_Y 8  /* and how much lower it is */
#define WINDOW_W (WINDOW_WIDTH + 2 * EDGE)
#define WINDOW_H (WINDOW_HEIGHT + TITLE_H + EDGE)
_Static_assert(WINDOW_WIDTH == COLUMNS * CELL_W + 2 * PADDING && WINDOW_HEIGHT == ROWS * CELL_H,
               "a window's text fills it, as a program's picture does");
#define TERMINALS_MAX 3 /* each takes 2 of the 8 descriptors, and 2 more to start */
#define WINDOWS_MAX   (TERMINALS_MAX + 3) /* and one of each other kind */
#define POINTER_W     12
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

struct window {
    int open;
    enum kind kind;
    int x, y;
    long id, to, from; /* a terminal's program, and the ends of its pipes */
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
    char text[ROWS][COLUMNS];
    unsigned int colors[ROWS][COLUMNS];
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

static void show_pointer(void)
{
    static const char *const shape[POINTER_H] = {
        "k...........", "kk..........", "kwk.........", "kwwk........", "kwwwk.......",
        "kwwwwk......", "kwwwwwk.....", "kwwwwwwk....", "kwwwwwwwk...", "kwwwwwwwwk..",
        "kwwwwwkkkkk.", "kwwkwwk.....", "kwk.kwwk....", "kk..kwwk....", "k....kwwk...",
        ".....kwwk...", "......kk....",
    };
    static unsigned int image[POINTER_H][POINTER_W];
    const int w = least(POINTER_W, width - pointer_x), h = least(POINTER_H, height - pointer_y);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            const char c = shape[y][x];
            image[y][x] = c == 'k'   ? 0x101010u
                          : c == 'w' ? COLOR_WHITE
                                     : frame[(long)(pointer_y + y) * width + pointer_x + x];
        }
    }
    const struct picture p = {
        &image[0][0],     POINTER_W,       (unsigned long)pointer_x, (unsigned long)pointer_y,
        (unsigned long)w, (unsigned long)h};
    draw(&p);
}

static void move_pointer(int x, int y)
{
    const struct rectangle screen = {0, 0, width, height};
    show(canvas_common((struct rectangle){pointer_x, pointer_y, POINTER_W, POINTER_H}, screen));
    pointer_x = x;
    pointer_y = y;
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

/* What is in a window, under its title. */
static void draw_inside(const struct window *w, int front)
{
    const int left = w->x + EDGE, top = w->y + TITLE_H;
    if (w->picture) {
        const struct rectangle r =
            canvas_common((struct rectangle){left, top, WINDOW_WIDTH, WINDOW_HEIGHT}, canvas.clip);
        for (int y = r.y; y < r.y + r.h; y++) {
            for (int x = r.x; x < r.x + r.w; x++) {
                frame[(long)y * width + x] = w->memory->pixels[y - top][x - left];
            }
        }
        return;
    }
    canvas_fill(&canvas, left, top, WINDOW_WIDTH, WINDOW_HEIGHT,
                w->kind == TERMINAL ? TERMINAL_BODY : themes[dark].body);
    for (int row = 0; row < ROWS; row++) {
        for (int column = 0; column < COLUMNS; column++) {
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

static void draw_window(const struct window *w, int front)
{
    const struct theme *t = &themes[dark];
    const struct rectangle all = {w->x, w->y, WINDOW_W, WINDOW_H};
    canvas_shadow(&canvas, (struct rectangle){all.x, all.y + SHADOW_Y, all.w, all.h}, SHADOW,
                  front ? t->shadow : t->shadow / 2);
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
    canvas_fill(&canvas, all.x + EDGE, all.y + EDGE, all.w - 2 * EDGE, TITLE_H - EDGE, t->title);
    char title[COLUMNS];
    title_of(w, title, sizeof title);
    canvas_text(&canvas, interface, all.x + 14, all.y + 8, all.w - CLOSE_W - 20, title,
                front ? t->text : t->dim);
    draw_cross(all.x + all.w - CLOSE_W / 2 - 5, all.y + TITLE_H / 2 - 5, front ? t->text : t->dim);
    draw_inside(w, front);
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
    int window; /* in the stack; -1: none is open */
    char letter;
};

static int start_open;
static int hovered = -1;                  /* what the pointer is on: an item, then Start's things */
static char clock_text[2][12] = {"", ""}; /* the time, the date */
static int connected;

static enum icon icon_of(const char *name)
{
    return strcmp(name, "sh") == 0      ? ICON_TERMINAL
           : strcmp(name, "paint") == 0 ? ICON_PAINT
                                        : ICON_PROGRAM;
}

static int bar_items(struct item items[ITEMS_MAX])
{
    static const enum icon icons[] = {ICON_START, ICON_FILES, ICON_TERMINAL, ICON_CALCULATOR,
                                      ICON_SYSTEM};
    int count = 0;
    for (; count < 5; count++) {
        items[count] = (struct item){icons[count], -1, ' '};
    }
    for (int i = 0; i < open_count; i++) {
        const struct window *w = stack[i];
        const enum icon icon = w->kind == FILES        ? ICON_FILES
                               : w->kind == CALCULATOR ? ICON_CALCULATOR
                               : w->kind == SYSTEM     ? ICON_SYSTEM
                                                       : icon_of(w->name);
        if (icon != ICON_PAINT && icon != ICON_PROGRAM) {
            for (int k = 1; k < 5; k++) {
                items[k].window = items[k].icon == icon ? i : items[k].window;
            }
        }
    }
    /* In the order of the windows' places, which does not change. */
    for (int k = 0; k < WINDOWS_MAX; k++) {
        for (int i = 0; i < open_count; i++) {
            if (stack[i] == &windows[k] && stack[i]->kind == TERMINAL &&
                icon_of(stack[i]->name) != ICON_TERMINAL) {
                items[count++] = (struct item){icon_of(stack[i]->name), i, stack[i]->name[0]};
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
                   : !start_open && items[i].window >= 0 && items[i].window == open_count - 1;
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

/* Show what the pointer is on. */
static void hover(int x, int y)
{
    int now = item_at(x, y);
    if (now < 0 && start_open) {
        now = thing_at(x, y);
    }
    if (now == hovered) {
        return;
    }
    if (now >= 20 || hovered >= 20) {
        menu_changed();
    } else {
        changed(0, height - BAR_H, width, BAR_H);
    }
    hovered = now;
}

/* Say which window is in front, if it was not said yet. */
static void say_front(void)
{
    static char said[COLUMNS];
    char title[COLUMNS] = "the desktop";
    if (start_open) {
        copy_string(title, "Start", sizeof title);
    } else if (open_count > 0) {
        title_of(stack[open_count - 1], title, sizeof title);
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
    draw_background();
    for (int i = 0; i < open_count; i++) {
        draw_window(stack[i], i == open_count - 1);
    }
    draw_bar();
    draw_start();
    show(canvas.clip);
    const struct rectangle pointer = {pointer_x, pointer_y, POINTER_W, POINTER_H};
    if (canvas_common(pointer, canvas.clip).w != 0) {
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
    for (int row = 0; row < ROWS; row++) {
        clear_cells(w, row, 0, COLUMNS);
    }
    w->row = w->column = 0;
}

static void new_line(struct window *w)
{
    w->column = 0;
    if (w->row + 1 < ROWS) {
        w->row++;
        return;
    }
    for (int row = 0; row + 1 < ROWS; row++) {
        for (int column = 0; column < COLUMNS; column++) {
            w->text[row][column] = w->text[row + 1][column];
            w->colors[row][column] = w->colors[row + 1][column];
        }
    }
    clear_cells(w, ROWS - 1, 0, COLUMNS);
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
        w->row = least(most(first, 1), ROWS) - 1;
        w->column = least(most(second, 1), COLUMNS) - 1;
    } else if (c == 'J') {
        const int row = w->row, column = w->column;
        clear_window(w);
        w->row = row;
        w->column = column;
    } else if (c == 'K') {
        clear_cells(w, w->row, w->column, COLUMNS);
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
        w->column = least((w->column / 8 + 1) * 8, COLUMNS - 1);
    } else if ((unsigned char)c >= ' ') {
        w->text[w->row][w->column] = c;
        w->colors[w->row][w->column] = w->color;
        if (++w->column == COLUMNS) {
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
    changed(w->x - SHADOW, w->y + SHADOW_Y - SHADOW, WINDOW_W + 2 * SHADOW, WINDOW_H + 2 * SHADOW);
}

static void bar_changed(void)
{
    changed(0, height - BAR_H, width, BAR_H);
}

static struct window *front(void)
{
    return open_count > 0 ? stack[open_count - 1] : NULL;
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
    open_count++;
    window_changed(front());
    bar_changed();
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
    clear_window(w);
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
        for (long at = 0; at < size && w->row + 1 < ROWS; at++) {
            if (text[at] == '\n' || w->column + 1 < COLUMNS) {
                put(w, text[at]);
            }
        }
        if (w->row + 1 < ROWS) {
            put(w, '\n');
        }
    }
    window_changed(w);
}

/* ---- Files ----------------------------------------------------------------------- */

#define ENTRIES_MAX 256
#define LIST_ROWS   (ROWS - 2) /* between the path and the keys */

static char folder[PATH_MAX_LENGTH + 1] = "/";
static char entries[ENTRIES_MAX][NAME_SIZE]; /* "name", or "name/" for a directory */
static int entry_count, selected, top_entry;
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
    for (int column = 0; column < COLUMNS && text[column] != '\0'; column++) {
        w->text[row][column] = text[column];
        w->colors[row][column] = color;
    }
}

/* Where the line after the one at `at` starts, as the window wraps them. */
static long line_after(long at)
{
    for (int column = 0; at < viewed_size && column < COLUMNS; column++) {
        if (viewed[at++] == '\n') {
            break;
        }
    }
    return at;
}

static void fill_files(struct window *w)
{
    clear_window(w);
    put_line(w, 0, folder, STRONG);
    const char *keys = "Enter open  Backspace up  Delete";
    if (viewed_size >= 0) {
        keys = "Up, Down, Page Up, Page Down  Backspace back";
        long at = viewed_from;
        for (int row = 1; row <= LIST_ROWS; row++) {
            const long end = line_after(at);
            for (int column = 0; at < end; at++, column++) {
                const char c = viewed[at];
                w->text[row][column] = c == '\n' || c == '\r' || c == '\t' ? ' ' : c;
            }
        }
    } else {
        top_entry = least(top_entry, selected);
        top_entry = most(top_entry, selected - LIST_ROWS + 1);
        for (int i = top_entry; i < entry_count && i - top_entry < LIST_ROWS; i++) {
            const int row = 1 + i - top_entry;
            const int is_directory = entries[i][strlen(entries[i]) - 1] == '/';
            w->text[row][0] = i == selected ? '>' : ' ';
            char line[COLUMNS - 1];
            copy_string(line, entries[i], sizeof line);
            for (int column = 0; line[column] != '\0'; column++) {
                w->text[row][column + 2] = line[column];
                w->colors[row][column + 2] = is_directory ? LINK : i == selected ? STRONG : TEXT;
            }
        }
    }
    put_line(w, ROWS - 1, files_message[0] != '\0' ? files_message : keys, NOTE);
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
    int lines = key == KEY_CODE_DOWN ? 1 : key == KEY_CODE_PAGE_DOWN ? LIST_ROWS - 1 : 0;
    for (; lines > 0 && line_after(viewed_from) < viewed_size; lines--) {
        viewed_from = line_after(viewed_from);
    }
    lines = key == KEY_CODE_UP ? 1 : key == KEY_CODE_PAGE_UP ? LIST_ROWS - 1 : 0;
    if (lines > 0) { /* wrapped lines are only known from the start on */
        static long starts[ROWS];
        int count = 0;
        for (long at = 0; at < viewed_from; at = line_after(at)) {
            starts[count++ % ROWS] = at;
        }
        viewed_from = count == 0 ? 0 : starts[most(count - lines, 0) % ROWS];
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
                       : key == KEY_CODE_PAGE_UP ? -LIST_ROWS
                                                 : LIST_ROWS;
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
    if (viewed_size >= 0 || deleting || row < 1 || row > LIST_ROWS || i >= entry_count) {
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
        to_front(items[i].window);
        return 1;
    }
    return i < 0 || i >= 5 ? 1 : handle_key(keys[i]);
}

/* 0: leave. */
static int handle_key(int key)
{
    if (start_open && key != KEY_CODE_SUPER && key != 'Q' - '@') {
        return start_key(key);
    }
    switch (key) {
    case 'Q' - '@':
        return 0;
    case 'T' - '@':
        open_terminal(program);
        return 1;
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
    case 'W' - '@':
        if (open_count > 0) {
            close_window(open_count - 1);
        }
        return 1;
    default:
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

static struct window *dragged; /* the front window, by its title */
static int grab_x, grab_y;

static int handle_click(int x, int y)
{
    if (y >= height - BAR_H) {
        return bar_click(x, y);
    }
    if (start_open) {
        return start_click(x, y);
    }
    for (int i = open_count - 1; i >= 0; i--) {
        struct window *w = stack[i];
        if (x < w->x || x >= w->x + WINDOW_W || y < w->y || y >= w->y + WINDOW_H) {
            continue;
        }
        if (y < w->y + TITLE_H && x >= w->x + WINDOW_W - CLOSE_W) {
            close_window(i);
            return 1;
        }
        if (i != open_count - 1) {
            to_front(i);
        }
        if (y < w->y + TITLE_H) {
            dragged = w;
            grab_x = x - w->x;
            grab_y = y - w->y;
        } else if (w->kind == FILES) {
            files_click(w, (y - w->y - TITLE_H) / CELL_H);
        }
        return 1;
    }
    return 1;
}

/* The mouse, for the program whose picture is in front and under it. */
static void send_mouse(const struct event *e)
{
    static struct window_input last; /* what it was told */
    static const struct window *over;
    struct window *w = front();
    const int x = w == NULL ? 0 : pointer_x - w->x - EDGE;
    const int y = w == NULL ? 0 : pointer_y - w->y - TITLE_H;
    const int inside = w != NULL && w->picture && dragged == NULL && !start_open && x >= 0 &&
                       x < WINDOW_WIDTH && y >= 0 && y < WINDOW_HEIGHT;
    if (!inside) {
        if (w != NULL && w == over && w->picture) { /* it left: no button is held there */
            last.buttons = 0;
            send_input(w, last);
        }
        over = NULL;
        return;
    }
    struct window_input now = {.key = -1, .x = x, .y = y, .buttons = (int)e->buttons};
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
        if ((int)e.x != pointer_x || (int)e.y != pointer_y) {
            move_pointer((int)e.x, (int)e.y);
            hover(pointer_x, pointer_y);
        }
        if (e.clicks > 0) {
            going = handle_click(pointer_x, pointer_y);
        }
        if ((e.buttons & 1) == 0) {
            dragged = NULL;
        }
        if (dragged != NULL && dragged == front()) {
            window_changed(dragged);
            dragged->x = least(most(pointer_x - grab_x, 60 - WINDOW_W), width - 60);
            dragged->y = least(most(pointer_y - grab_y, 0), height - BAR_H - TITLE_H);
            window_changed(dragged);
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
