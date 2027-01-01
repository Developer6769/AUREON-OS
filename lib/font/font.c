/*
 * lib/font/font.c - Text at any size, with smooth edges. See font.h.
 *
 * Every line of the outline adds, in the rows it passes, how far it goes down
 * (up counts less than nothing) to the pixel it passes through, and to all
 * right of it. Summed along a row, that is the part of each pixel inside.
 */
#include "lib/font/font.h"

#include <stddef.h>

#define ONE         256 /* a pixel */
#define CURVE_LINES 8   /* that a curve is drawn as */

struct canvas {
    int32_t *cells;
    int width, height;
};

struct spot {
    int x, y; /* 1/256 pixel, y down, from the image's corner */
};

static const struct font_glyph *glyph_of(const struct font *font, char c)
{
    return &font->glyphs[c >= ' ' && c <= '~' ? c - ' ' : '?' - ' '];
}

/* Divided, and rounded down also below 0. */
static int floor_div(int64_t a, int64_t b)
{
    return (int)(a / b - (a % b < 0));
}

int font_advance(const struct font *font, char c, int size)
{
    return (int)(((int64_t)glyph_of(font, c)->advance * size + font->units / 2) / font->units);
}

int font_ascent(const struct font *font, int size)
{
    return -floor_div(-(int64_t)font->ascent * size, (int64_t)font->units * 64);
}

int font_descent(const struct font *font, int size)
{
    return -floor_div(-(int64_t)font->descent * size, (int64_t)font->units * 64);
}

/* In row `y`, a line from x0 to x1 that goes down by `down`. */
static void add_in_row(const struct canvas *to, int y, int x0, int x1, int down)
{
    int32_t *row = to->cells + (ptrdiff_t)y * to->width;
    const int left = x0 < x1 ? x0 : x1, right = x0 < x1 ? x1 : x0;
    int done = 0;
    for (int x = left; done != down || x == left;) {
        const int cell = x / ONE;
        const int end = right < (cell + 1) * ONE ? right : (cell + 1) * ONE;
        const int until =
            end == right ? down : (int)((int64_t)down * (end - left) / (right - left));
        const int part = until - done;
        /* Of this pixel, what is right of the line; of the next ones, all. */
        const int inside = part * (2 * ONE - (x - cell * ONE) - (end - cell * ONE));
        if (cell < to->width) {
            row[cell] += inside;
        }
        if (cell + 1 < to->width) {
            row[cell + 1] += part * 2 * ONE - inside;
        }
        done = until;
        x = end;
        if (end == right) {
            break;
        }
    }
}

static void add_line(const struct canvas *to, struct spot a, struct spot b)
{
    const int way = a.y < b.y ? 1 : -1;
    const struct spot top = way > 0 ? a : b, low = way > 0 ? b : a;
    int x = top.x;
    for (int y = top.y; y < low.y;) {
        const int row = y / ONE;
        const int end = low.y < (row + 1) * ONE ? low.y : (row + 1) * ONE;
        const int next = top.x + (int)((int64_t)(low.x - top.x) * (end - top.y) / (low.y - top.y));
        if (row < to->height) {
            add_in_row(to, row, x, next, way * (end - y));
        }
        x = next;
        y = end;
    }
}

static void add_curve(const struct canvas *to, struct spot a, struct spot pull, struct spot b)
{
    struct spot from = a;
    for (int i = 1; i <= CURVE_LINES; i++) {
        const int j = CURVE_LINES - i, all = CURVE_LINES * CURVE_LINES;
        const struct spot next = {(j * j * a.x + 2 * i * j * pull.x + i * i * b.x) / all,
                                  (j * j * a.y + 2 * i * j * pull.y + i * i * b.y) / all};
        add_line(to, from, next);
        from = next;
    }
}

static int x_of(const struct font *font, const struct font_point *point)
{
    return point->x + floor_div((int64_t)point->y * font->slant, 256);
}

bool font_draw(const struct font *font, char c, int size, uint8_t *coverage, int32_t *scratch,
               int room, struct font_image *image)
{
    const struct font_glyph *glyph = glyph_of(font, c);
    const struct font_point *points = font->points + glyph->first;
    *image = (struct font_image){0, 0, 0, 0};
    if (glyph->count == 0) {
        return true;
    }
    int left = x_of(font, points), right = left, low = points[0].y, high = low;
    for (size_t i = 1; i < glyph->count; i++) {
        const int x = x_of(font, &points[i]);
        left = x < left ? x : left;
        right = x > right ? x : right;
        low = points[i].y < low ? points[i].y : low;
        high = points[i].y > high ? points[i].y : high;
    }
    const int64_t pixel = (int64_t)font->units * 64; /* of units times size */
    image->left = floor_div((int64_t)left * size, pixel);
    image->top = -floor_div(-(int64_t)high * size, pixel);
    image->width = -floor_div(-(int64_t)right * size, pixel) - image->left;
    image->height = image->top - floor_div((int64_t)low * size, pixel);
    if (image->width <= 0 || image->height <= 0 || image->width > room / image->height) {
        return false;
    }
    const struct canvas to = {scratch, image->width, image->height};
    const int all = image->width * image->height;
    for (int i = 0; i < all; i++) {
        scratch[i] = 0;
    }

    struct spot start = {0, 0}, at = {0, 0}, pull = {0, 0};
    bool begins = true, curved = false;
    for (size_t i = 0; i < glyph->count; i++) {
        const struct spot spot = {
            floor_div((int64_t)x_of(font, &points[i]) * size * ONE, pixel) - image->left * ONE,
            image->top * ONE - floor_div((int64_t)points[i].y * size * ONE, pixel)};
        if (begins) {
            start = at = spot;
        } else if ((points[i].flags & FONT_ON) == 0) {
            pull = spot;
        } else if (curved) {
            add_curve(&to, at, pull, spot);
            at = spot;
        } else {
            add_line(&to, at, spot);
            at = spot;
        }
        curved = !begins && (points[i].flags & FONT_ON) == 0;
        begins = false;
        if ((points[i].flags & FONT_END) != 0) {
            if (curved) {
                add_curve(&to, at, pull, start);
            } else {
                add_line(&to, at, start);
            }
            begins = true;
            curved = false;
        }
    }

    for (int y = 0; y < image->height; y++) {
        int32_t sum = 0;
        for (int x = 0; x < image->width; x++) {
            sum += scratch[y * image->width + x];
            const int32_t part = (sum < 0 ? -sum : sum) / (2 * ONE);
            coverage[y * image->width + x] = (uint8_t)(part > 255 ? 255 : part);
        }
    }
    return true;
}
