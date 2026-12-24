/*
 * user/desk.c - Windows in user space.
 *
 *   desk [program]   terminals, each running a program (/bin/sh if none is
 *                    named), and a window with the state of the system
 *
 * Everything here runs in ring 3: it takes the screen, draws every pixel in
 * memory of its own and hands the kernel the rectangles that changed, and
 * waits in one place for a key, the mouse or the output of a program. The
 * kernel's own desktop (kernel/desktop.c) is what this is to replace.
 *
 * Ctrl+T a terminal, Ctrl+S the system, Ctrl+N the next window, Ctrl+W
 * closes this one, Ctrl+Q leaves. With the mouse: a title bar moves its
 * window, the square in it closes it, the bottom bar has buttons. Other keys
 * go to the program in front. Ctrl+C ends desk itself, whatever it is doing.
 */
#include "aureon.h"
#include "drivers/video/font.h"

#define CELL_W        12 /* as the console's: the font twice its size */
#define CELL_H        18
#define COLUMNS       62
#define ROWS          22
#define BAR_H         34
#define TITLE_H       28
#define EDGE          2
#define WINDOW_W      (COLUMNS * CELL_W + 2 * EDGE)
#define WINDOW_H      (ROWS * CELL_H + TITLE_H + EDGE)
#define TERMINALS_MAX 3 /* each takes 2 of the 8 descriptors, and 2 more to start */
#define WINDOWS_MAX   (TERMINALS_MAX + 1)
#define POINTER_W     12
#define POINTER_H     17

#define COLOR_TEXT   0xd0d0d0u
#define COLOR_BODY   0x10131cu
#define COLOR_BAR    0x171c2au
#define COLOR_FRONT  0x2f6f8fu
#define COLOR_BEHIND 0x343b4du
#define COLOR_WHITE  0xffffffu

struct rectangle {
    int x, y, w, h;
};

struct window {
    int open, is_system;
    int x, y;
    long id, to, from; /* a terminal's program, and the ends of its pipes */
    int number;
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
static unsigned int *frame; /* the whole screen, but the pointer */
static int width, height;
static struct rectangle damage; /* what of it is out of date */
static struct rectangle clip;   /* where drawing has an effect */
static int pointer_x, pointer_y;
static const char *program = "/bin/sh";
static char program_name[COLUMNS];

/* ---- Drawing --------------------------------------------------------------- */

static int least(int a, int b)
{
    return a < b ? a : b;
}

static int most(int a, int b)
{
    return a > b ? a : b;
}

static struct rectangle common(struct rectangle a, struct rectangle b)
{
    const int x = most(a.x, b.x), y = most(a.y, b.y);
    const int w = least(a.x + a.w, b.x + b.w) - x, h = least(a.y + a.h, b.y + b.h) - y;
    return w > 0 && h > 0 ? (struct rectangle){x, y, w, h} : (struct rectangle){0, 0, 0, 0};
}

static void fill(int x, int y, int w, int h, unsigned int color)
{
    const struct rectangle r = common((struct rectangle){x, y, w, h}, clip);
    for (int row = r.y; row < r.y + r.h; row++) {
        unsigned int *to = frame + (long)row * width;
        for (int column = r.x; column < r.x + r.w; column++) {
            to[column] = color;
        }
    }
}

static void draw_char(int x, int y, char c, unsigned int color)
{
    if (c == ' ' || x + CELL_W <= clip.x || x >= clip.x + clip.w || y + CELL_H <= clip.y ||
        y >= clip.y + clip.h) {
        return;
    }
    for (int row = 0; row < FONT_GLYPH_HEIGHT; row++) {
        const unsigned int bits = font_glyph_row(c, (unsigned int)row);
        for (int column = 0; column < FONT_GLYPH_WIDTH; column++) {
            if ((bits >> (FONT_GLYPH_WIDTH - 1 - column) & 1) != 0) {
                fill(x + 2 * column, y + 2 + 2 * row, 2, 2, color);
            }
        }
    }
}

static int draw_text(int x, int y, const char *text, unsigned int color)
{
    for (; *text != '\0'; text++, x += CELL_W) {
        draw_char(x, y, *text, color);
    }
    return x;
}

/* The rectangle has to be drawn again. */
static void changed(int x, int y, int w, int h)
{
    const struct rectangle screen = {0, 0, width, height};
    const struct rectangle r = common((struct rectangle){x, y, w, h}, screen);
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
    show(common((struct rectangle){pointer_x, pointer_y, POINTER_W, POINTER_H}, screen));
    pointer_x = x;
    pointer_y = y;
    show_pointer();
}

/* ---- What there is to see ---------------------------------------------------- */

static const struct button {
    const char *label;
    char key; /* what it does is what this key does */
} buttons[] = {{"Terminal", 'T' - '@'}, {"System", 'S' - '@'}, {"Leave", 'Q' - '@'}};
#define BUTTONS (int)(sizeof buttons / sizeof buttons[0])

/* Button `i`'s left edge, and its width. */
static int button_at(int i, int *w)
{
    int x = width;
    for (int k = BUTTONS - 1; k >= i; k--) {
        *w = (int)strlen(buttons[k].label) * CELL_W + 16;
        x -= *w + 8;
    }
    return x;
}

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
    size_t n = add(out, 0, size, w->is_system ? "System" : program_name);
    if (!w->is_system) {
        n = add(out, n, size, " ");
        add(out, n, size, digit);
    }
}

static void draw_window(const struct window *w, int front)
{
    const unsigned int color = front ? COLOR_FRONT : COLOR_BEHIND;
    const struct rectangle all = {w->x, w->y, WINDOW_W, WINDOW_H};
    if (common(all, clip).w == 0) {
        return;
    }
    fill(w->x, w->y, WINDOW_W, WINDOW_H, color);
    fill(w->x + EDGE, w->y + TITLE_H, WINDOW_W - 2 * EDGE, WINDOW_H - TITLE_H - EDGE, COLOR_BODY);
    char title[COLUMNS];
    title_of(w, title, sizeof title);
    draw_text(w->x + 10, w->y + 5, title, COLOR_WHITE);
    fill(w->x + WINDOW_W - 22, w->y + 8, 12, 12, 0xff6b6bu);
    for (int row = 0; row < ROWS; row++) {
        for (int column = 0; column < COLUMNS; column++) {
            draw_char(w->x + EDGE + column * CELL_W, w->y + TITLE_H + row * CELL_H,
                      w->text[row][column], w->colors[row][column]);
        }
    }
    if (!w->is_system && front) {
        fill(w->x + EDGE + w->column * CELL_W, w->y + TITLE_H + w->row * CELL_H + CELL_H - 2,
             CELL_W - 2, 2, COLOR_WHITE);
    }
}

/* Bring the frame and the screen up to date. */
static void redraw(void)
{
    if (damage.w == 0) {
        return;
    }
    clip = damage;
    damage.w = 0;
    for (int y = clip.y; y < clip.y + clip.h; y++) {
        const unsigned int t = (unsigned int)(y * 64 / height);
        fill(clip.x, y, clip.w, 1, (0x10u + t / 2) << 16 | (0x20u + t) << 8 | (0x38u + t));
    }
    for (int i = 0; i < open_count; i++) {
        draw_window(stack[i], i == open_count - 1);
    }
    fill(0, height - BAR_H, width, BAR_H, COLOR_BAR);
    char status[COLUMNS] = "Ctrl+T opens a terminal";
    if (open_count > 0) {
        title_of(stack[open_count - 1], status, sizeof status);
        add(status, strlen(status), sizeof status, " | Ctrl+N next, Ctrl+W close");
    }
    draw_text(12, height - BAR_H + 8, status, COLOR_TEXT);
    for (int i = 0; i < BUTTONS; i++) {
        int w;
        const int x = button_at(i, &w);
        fill(x, height - BAR_H + 4, w, BAR_H - 8, COLOR_BEHIND);
        draw_text(x + 8, height - BAR_H + 8, buttons[i].label, COLOR_WHITE);
    }
    show(clip);
    const struct rectangle pointer = {pointer_x, pointer_y, POINTER_W, POINTER_H};
    if (common(pointer, clip).w != 0) {
        show_pointer();
    }
}

/* ---- A terminal's text --------------------------------------------------------- */

static void clear_cells(struct window *w, int row, int from, int to)
{
    for (int column = from; column < to; column++) {
        w->text[row][column] = ' ';
        w->colors[row][column] = COLOR_TEXT;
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
                                               : COLOR_TEXT;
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
    changed(w->x, w->y, WINDOW_W, WINDOW_H);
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

static struct window *new_window(int is_system)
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
    w->is_system = is_system;
    w->color = COLOR_TEXT;
    w->escape = 0;
    w->x = most(least(40 + 150 * step, width - WINDOW_W - 10), 0);
    w->y = most(least(30 + 90 * step, height - BAR_H - WINDOW_H - 10), 0);
    clear_window(w);
    stack[open_count++] = w;
    window_changed(w);
    bar_changed();
    return w;
}

static void open_terminal(void)
{
    int terminals = 0;
    for (int i = 0; i < open_count; i++) {
        terminals += !stack[i]->is_system;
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
    char *const args[] = {(char *)program, NULL};
    const struct spawn_io io = {environ, in[0], out[1]};
    const long id = spawn_io(program, args, &io);
    close(in[0]); /* the child has these: its end is then the pipes' */
    close(out[1]);
    struct window *w = id < 0 ? NULL : new_window(0);
    if (w == NULL) {
        close(in[1]);
        close(out[0]);
        return;
    }
    w->id = id;
    w->to = in[1];
    w->from = out[0];
    w->number = ++terminals_made;
}

static void close_window(int i)
{
    window_changed(stack[i]);
    struct window *w = unstack(i);
    if (!w->is_system) {
        kill(w->id); /* if it has not ended by itself */
        close(w->to);
        close(w->from);
        wait_program(w->id);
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

static void open_system(void)
{
    for (int i = 0; i < open_count; i++) {
        if (stack[i]->is_system) {
            to_front(i);
            return;
        }
    }
    struct window *w = new_window(1);
    if (w != NULL) {
        fill_system(w);
    }
}

/* ---- Input ----------------------------------------------------------------------- */

/* 0: leave. */
static int handle_key(int key)
{
    switch (key) {
    case 'Q' - '@':
        return 0;
    case 'T' - '@':
        open_terminal();
        return 1;
    case 'S' - '@':
        open_system();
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
    if (w != NULL && !w->is_system && ready(1ul << w->to) > 0) {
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
        for (int i = 0; i < BUTTONS; i++) {
            int w;
            const int left = button_at(i, &w);
            if (x >= left && x < left + w) {
                return handle_key(buttons[i].key);
            }
        }
        return 1;
    }
    for (int i = open_count - 1; i >= 0; i--) {
        struct window *w = stack[i];
        if (x < w->x || x >= w->x + WINDOW_W || y < w->y || y >= w->y + WINDOW_H) {
            continue;
        }
        if (y < w->y + TITLE_H && x >= w->x + WINDOW_W - 28) {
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
        }
        return 1;
    }
    return 1;
}

/* What the programs wrote. One that ended takes its window along. */
static void read_programs(void)
{
    static char text[4096];
    for (int i = open_count - 1; i >= 0; i--) {
        struct window *w = stack[i];
        if (w->is_system || ready(1ul << w->from) <= 0) {
            continue;
        }
        const long got = read(w->from, text, sizeof text);
        if (got <= 0) {
            close_window(i);
            continue;
        }
        put_text(w, text, (size_t)got);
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
    const char *name = program;
    for (const char *c = program; *c != '\0'; c++) {
        name = *c == '/' ? c + 1 : name;
    }
    copy_string(program_name, name, 32);

    unsigned long size[2];
    const long error = take_screen(size);
    if (error != 0) {
        print("desk: the screen: ");
        print(error_name(error));
        print("\n");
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
    changed(0, 0, width, height);
    open_terminal();
    unsigned long next_look = 0;
    for (int going = 1; going;) {
        redraw();
        struct event e = {.timeout_ms = 2000};
        for (int i = 0; i < open_count; i++) {
            e.fds |= stack[i]->is_system ? 0 : 1ul << stack[i]->from;
        }
        if (wait_event(&e) < 0) {
            break;
        }
        read_programs();
        if ((int)e.x != pointer_x || (int)e.y != pointer_y) {
            move_pointer((int)e.x, (int)e.y);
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
        if (e.key >= 0 && going) {
            going = handle_key((int)e.key);
        }
        if (time_ms() >= next_look) {
            next_look = time_ms() + 2000;
            for (int i = 0; i < open_count; i++) {
                if (stack[i]->is_system) {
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
