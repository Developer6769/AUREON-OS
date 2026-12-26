/*
 * user/desk.c - Windows in user space.
 *
 *   desk [program]   terminals, each running a program (/bin/sh if none is
 *                    named), the files, a calculator and the system's state
 *
 * Everything here runs in ring 3: it takes the screen, draws every pixel in
 * memory of its own and hands the kernel the rectangles that changed, and
 * waits in one place for a key, the mouse or the output of a program. The
 * kernel's own desktop (kernel/desktop.c) is what this is to replace.
 *
 * Ctrl+T a terminal, Ctrl+F the files, Ctrl+K the calculator, Ctrl+S the
 * system, Ctrl+N the next window, Ctrl+W closes this one, Ctrl+Q leaves. With the mouse: a title
 * bar moves its window, the square in it closes it, the bottom bar has buttons. Other keys go to
 * the program in front. Ctrl+C ends desk itself, whatever it is doing.
 */
#include "aureon.h"
#include "drivers/video/font.h"
#include "lib/expr.h"
#include "lib/key_codes.h"
#include "lib/path.h"
#include "window.h"

#define CELL_W   12 /* as the console's: the font twice its size */
#define CELL_H   18
#define COLUMNS  62
#define ROWS     22
#define BAR_H    34
#define TITLE_H  28
#define EDGE     2
#define WINDOW_W (COLUMNS * CELL_W + 2 * EDGE)
#define WINDOW_H (ROWS * CELL_H + TITLE_H + EDGE)
_Static_assert(WINDOW_WIDTH == COLUMNS * CELL_W && WINDOW_HEIGHT == ROWS * CELL_H,
               "a program's picture fills its window");
#define TERMINALS_MAX 3 /* each takes 2 of the 8 descriptors, and 2 more to start */
#define WINDOWS_MAX   (TERMINALS_MAX + 3) /* and one of each other kind */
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
    int picture;                  /* it draws there, and has no text */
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
static unsigned int *frame; /* the whole screen, but the pointer */
static int width, height;
static struct rectangle damage; /* what of it is out of date */
static struct rectangle clip;   /* where drawing has an effect */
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
} buttons[] = {{"Terminal", 'T' - '@'},
               {"Files", 'F' - '@'},
               {"Calculator", 'K' - '@'},
               {"System", 'S' - '@'},
               {"Leave", 'Q' - '@'}};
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
    static const char *const names[] = {"", "Files", "Calculator", "System"};
    const char digit[2] = {(char)('0' + w->number % 10), '\0'};
    size_t n = add(out, 0, size, w->kind == TERMINAL ? w->name : names[w->kind]);
    if (w->kind == TERMINAL) {
        n = add(out, n, size, " ");
        n = add(out, n, size, digit);
        add(out, n, size, w->ended ? " ended - any key closes it" : "");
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
    if (w->picture) {
        const int left = w->x + EDGE, top = w->y + TITLE_H;
        const struct rectangle r =
            common((struct rectangle){left, top, WINDOW_WIDTH, WINDOW_HEIGHT}, clip);
        for (int y = r.y; y < r.y + r.h; y++) {
            for (int x = r.x; x < r.x + r.w; x++) {
                frame[(long)y * width + x] = w->memory->pixels[y - top][x - left];
            }
        }
        return;
    }
    for (int row = 0; row < ROWS; row++) {
        for (int column = 0; column < COLUMNS; column++) {
            draw_char(w->x + EDGE + column * CELL_W, w->y + TITLE_H + row * CELL_H,
                      w->text[row][column], w->colors[row][column]);
        }
    }
    if ((w->kind == TERMINAL || w->kind == CALCULATOR) && front) {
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
    int ignored;
    const int room = (button_at(0, &ignored) - 24) / CELL_W;
    status[least(most(room, 0), COLUMNS - 1)] = '\0';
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
    w->color = COLOR_TEXT;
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
    /* A window to draw in, for all but the shell. Without memory for it the
     * program still runs, with its text. */
    const int is_shell = strcmp(path, "/bin/sh") == 0;
    const long memory = is_shell ? -1 : share(sizeof(struct window_memory));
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
    w->hold = !is_shell;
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
        write_fd(w->to, "*", 1);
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
    put_line(w, 0, folder, COLOR_WHITE);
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
                w->colors[row][column + 2] = i == selected  ? COLOR_WHITE
                                             : is_directory ? 0x6ca8ffu
                                                            : COLOR_TEXT;
            }
        }
    }
    put_line(w, ROWS - 1, files_message[0] != '\0' ? files_message : keys, 0xf5d56eu);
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

/* 0: leave. */
static int handle_key(int key)
{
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
    const int inside = w != NULL && w->picture && dragged == NULL && x >= 0 && x < WINDOW_WIDTH &&
                       y >= 0 && y < WINDOW_HEIGHT;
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
        if (w->memory != NULL && __atomic_load_n(&w->memory->opened, __ATOMIC_ACQUIRE) != 0) {
            w->picture = 1;
        }
        if (!w->picture) { /* else it only says that it drew */
            put_text(w, text, (size_t)got);
        }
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
    changed(0, 0, width, height);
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
