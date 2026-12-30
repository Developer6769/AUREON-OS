/*
 * user/utils/paint.c - Draw with the mouse, in a window of desk.
 *
 * The strip at the top chooses the color, or the keys 1 to 8 do. F fills the
 * picture with it, C clears the picture, Q ends.
 */
#include "window.h"

#define STRIP  28 /* the colors' height */
#define COLORS 8
#define BRUSH  2 /* pixels to each side */
#define PAPER  0xf4f4f0u

static const unsigned int colors[COLORS] = {
    0x101010, 0xe04040, 0x40a040, 0xe0b020, 0x3070e0, 0x9040c0, 0x30b0b0, PAPER,
};

static struct window_memory *window;
static int color; /* the chosen one */

static void fill(int x, int y, int w, int h, unsigned int c)
{
    for (int row = y < 0 ? 0 : y; row < y + h && row < WINDOW_HEIGHT_MAX; row++) {
        for (int column = x < 0 ? 0 : x; column < x + w && column < WINDOW_WIDTH_MAX; column++) {
            window->pixels[row][column] = c;
        }
    }
}

static void draw_strip(void)
{
    const int w = window->width / COLORS;
    fill(0, 0, WINDOW_WIDTH_MAX, STRIP, PAPER);
    for (int i = 0; i < COLORS; i++) {
        fill(i * w, 0, w, STRIP, colors[i]);
        fill(i * w, STRIP - 4, w, 4, i == color ? 0xffffffu : 0x343b4du);
    }
}

static int size_of(int n)
{
    return n < 0 ? -n : n;
}

/* A line of brush marks, clear of the strip. */
static void draw_line(int from_x, int from_y, int to_x, int to_y)
{
    const int dx = to_x - from_x, dy = to_y - from_y;
    const int steps = size_of(dx) > size_of(dy) ? size_of(dx) : size_of(dy);
    for (int i = 0; i <= steps; i++) {
        const int x = from_x + (steps > 0 ? dx * i / steps : 0);
        const int y = from_y + (steps > 0 ? dy * i / steps : 0);
        const int top = y - BRUSH < STRIP ? STRIP : y - BRUSH;
        fill(x - BRUSH, top, 2 * BRUSH + 1, y + BRUSH + 1 - top, colors[color]);
    }
}

int main(void)
{
    window = window_open();
    if (window == NULL) {
        print("paint: needs a window: start it in desk, from Files or a terminal\n");
        return 1;
    }
    fill(0, 0, WINDOW_WIDTH_MAX, WINDOW_HEIGHT_MAX, PAPER); /* also what a larger window shows */
    draw_strip();
    window_show();
    int drawing = 0, x = 0, y = 0;
    struct window_input input;
    while (window_wait(window, &input)) {
        if (input.key == WINDOW_TICK) {
            continue;
        } else if (input.key == WINDOW_CHANGED) {
            draw_strip();
        } else if (input.key == WINDOW_MOUSE) {
            const int held = input.buttons & 1;
            if (held && !drawing && input.y < STRIP) {
                const int chosen = input.x * COLORS / window->width;
                color = chosen < COLORS ? chosen : COLORS - 1;
                draw_strip();
            } else if (held) {
                draw_line(drawing ? x : input.x, drawing ? y : input.y, input.x, input.y);
                drawing = 1;
            }
            const int nothing = !held;
            drawing = held && drawing;
            x = input.x;
            y = input.y;
            if (nothing) {
                continue;
            }
        } else if (input.key >= '1' && input.key < '1' + COLORS) {
            color = input.key - '1';
            draw_strip();
        } else if (input.key == 'f' || input.key == 'c') {
            fill(0, STRIP, WINDOW_WIDTH_MAX, WINDOW_HEIGHT_MAX - STRIP,
                 input.key == 'f' ? colors[color] : PAPER);
        } else if (input.key == 'q') {
            break;
        }
        window_show();
    }
    return 0;
}
