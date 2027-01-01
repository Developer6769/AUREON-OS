/*
 * user/lib/canvas.c - Drawing in memory. See canvas.h.
 */
#include "canvas.h"

#include "drivers/video/font.h"

#include <stddef.h>

/* ---- Rectangles --------------------------------------------------------------- */

struct rectangle canvas_common(struct rectangle a, struct rectangle b)
{
    const int x = a.x > b.x ? a.x : b.x, y = a.y > b.y ? a.y : b.y;
    const int right = a.x + a.w < b.x + b.w ? a.x + a.w : b.x + b.w;
    const int low = a.y + a.h < b.y + b.h ? a.y + a.h : b.y + b.h;
    return right > x && low > y ? (struct rectangle){x, y, right - x, low - y}
                                : (struct rectangle){0, 0, 0, 0};
}

unsigned int canvas_mix(unsigned int below, unsigned int above, int alpha)
{
    /* Red and blue at once, then green; 255 is made 256 to divide by shifting. */
    const unsigned int a = (unsigned int)(alpha + (alpha >> 7)), b = 256 - a;
    return (((below & 0xff00ff) * b + (above & 0xff00ff) * a) >> 8 & 0xff00ff) |
           (((below & 0x00ff00) * b + (above & 0x00ff00) * a) >> 8 & 0x00ff00);
}

void canvas_fill(struct canvas *c, int x, int y, int w, int h, unsigned int color)
{
    const struct rectangle r = canvas_common((struct rectangle){x, y, w, h}, c->clip);
    for (int row = r.y; row < r.y + r.h; row++) {
        unsigned int *to = c->pixels + (ptrdiff_t)row * c->width;
        for (int column = r.x; column < r.x + r.w; column++) {
            to[column] = color;
        }
    }
}

int canvas_corner(int radius, int x, int y)
{
    /* 8 by 8 spots in the pixel, in 1/16 of one. */
    int inside = 0;
    for (int i = 1; i < 16; i += 2) {
        for (int j = 1; j < 16; j += 2) {
            const int dx = 16 * (radius - x) - i, dy = 16 * (radius - y) - j;
            inside += dx <= 0 || dy <= 0 || dx * dx + dy * dy <= 256 * radius * radius;
        }
    }
    return inside * 255 / 64;
}

void canvas_round(struct canvas *c, struct rectangle r, int radius, unsigned int color, int alpha)
{
    const struct rectangle seen = canvas_common(r, c->clip);
    for (int y = seen.y; y < seen.y + seen.h; y++) {
        unsigned int *to = c->pixels + (ptrdiff_t)y * c->width;
        const int from_top = y - r.y, from_low = r.y + r.h - 1 - y;
        const int dy = from_top < from_low ? from_top : from_low;
        for (int x = seen.x; x < seen.x + seen.w; x++) {
            const int from_left = x - r.x, from_right = r.x + r.w - 1 - x;
            const int dx = from_left < from_right ? from_left : from_right;
            const int part = dx < radius && dy < radius ? canvas_corner(radius, dx, dy) : 255;
            to[x] = canvas_mix(to[x], color, part * alpha / 255);
        }
    }
}

void canvas_shadow(struct canvas *c, struct rectangle r, int reach, int alpha)
{
    /* By the square of the distance, so that no root is needed for a pixel. */
    static unsigned char fade[CANVAS_REACH * CANVAS_REACH];
    static int fade_reach, fade_alpha;
    if (fade_reach != reach || fade_alpha != alpha) {
        int distance = 0;
        for (int i = 0; i < reach * reach; i++) {
            distance += (distance + 1) * (distance + 1) <= i;
            fade[i] =
                (unsigned char)(alpha * (reach - distance) * (reach - distance) / (reach * reach));
        }
        fade_reach = reach;
        fade_alpha = alpha;
    }
    const struct rectangle around = {r.x - reach, r.y - reach, r.w + 2 * reach, r.h + 2 * reach};
    const struct rectangle seen = canvas_common(around, c->clip);
    /* As if its corners were as round as half of what the shadow reaches. */
    const int in = reach / 2;
    for (int y = seen.y; y < seen.y + seen.h; y++) {
        unsigned int *to = c->pixels + (ptrdiff_t)y * c->width;
        const int above = r.y + in - y, below = y - (r.y + r.h - 1 - in);
        const int dy = above > 0 ? above : below > 0 ? below : 0;
        const int inside = y >= r.y && y < r.y + r.h;
        for (int x = seen.x; x < seen.x + seen.w; x++) {
            if (inside && x >= r.x + in && x < r.x + r.w - in) {
                to[x] = canvas_mix(to[x], 0, fade[0]);
                continue;
            }
            const int before = r.x + in - x, after = x - (r.x + r.w - 1 - in);
            const int dx = before > 0 ? before : after > 0 ? after : 0;
            int square = dx * dx + dy * dy;
            /* From the round corner on: (d - in)^2, near enough. */
            int d = 0;
            for (int step = 32; step > 0; step /= 2) {
                d += (d + step) * (d + step) <= square ? step : 0;
            }
            d = d > in ? d - in : 0;
            square = d * d;
            if (square < reach * reach) {
                to[x] = canvas_mix(to[x], 0, fade[square]);
            }
        }
    }
}

/* ---- Text ---------------------------------------------------------------------- */

/* Characters that were drawn before, for a few styles. When there is no room
 * for more, all are forgotten. */
#define STYLES     16
#define POOL       (256 * 1024)
#define GLYPH_ROOM (96 * 96)

struct kept {
    int drawn;
    int at; /* in the pool */
    struct font_image image;
};

static struct {
    struct text_style style;
    struct kept glyphs[FONT_CHARS];
} styles[STYLES];
static int style_count, pool_used;
static uint8_t pool[POOL];

static struct kept *kept_glyph(struct text_style style, char character)
{
    static int32_t scratch[GLYPH_ROOM];
    int i = 0;
    while (i < style_count &&
           (styles[i].style.font != style.font || styles[i].style.size != style.size)) {
        i++;
    }
    if (i == STYLES || pool_used + GLYPH_ROOM > POOL) {
        style_count = pool_used = i = 0;
    }
    if (i == style_count) {
        style_count++;
        styles[i].style = style;
        for (int k = 0; k < FONT_CHARS; k++) {
            styles[i].glyphs[k].drawn = 0;
        }
    }
    const char c = character >= ' ' && character <= '~' ? character : '?';
    struct kept *kept = &styles[i].glyphs[c - ' '];
    if (!kept->drawn) {
        kept->drawn = 1;
        kept->at = pool_used;
        if (font_draw(style.font, c, style.size, pool + pool_used, scratch, GLYPH_ROOM,
                      &kept->image)) {
            pool_used += kept->image.width * kept->image.height;
        } else {
            kept->image.width = 0; /* too large to draw */
        }
    }
    return kept;
}

/* With the line it stands on at `line`. */
static void draw_on_line(struct canvas *c, struct text_style style, int x, int line, char character,
                         unsigned int color)
{
    const struct kept *kept = kept_glyph(style, character);
    const struct font_image *image = &kept->image;
    const int left = x + image->left, top = line - image->top;
    const struct rectangle seen =
        canvas_common((struct rectangle){left, top, image->width, image->height}, c->clip);
    for (int row = seen.y; row < seen.y + seen.h; row++) {
        const uint8_t *from = pool + kept->at + (row - top) * image->width - left;
        unsigned int *to = c->pixels + (ptrdiff_t)row * c->width;
        for (int column = seen.x; column < seen.x + seen.w; column++) {
            if (from[column] != 0) {
                to[column] = canvas_mix(to[column], color, from[column]);
            }
        }
    }
}

void canvas_char(struct canvas *c, struct text_style style, int x, int y, char character,
                 unsigned int color)
{
    draw_on_line(c, style, x, y + font_ascent(style.font, style.size), character, color);
}

int canvas_text(struct canvas *c, struct text_style style, int x, int y, int room, const char *text,
                unsigned int color)
{
    const int line = y + font_ascent(style.font, style.size);
    int at = 0; /* in 1/64 pixel */
    for (; *text != '\0'; text++) {
        const int next = at + font_advance(style.font, *text, style.size);
        if (next > room * 64) {
            break;
        }
        draw_on_line(c, style, x + (at + 32) / 64, line, *text, color);
        at = next;
    }
    return x + (at + 32) / 64;
}

int canvas_pixel_text(struct canvas *c, int scale, int x, int y, int room, const char *text,
                      unsigned int color)
{
    const int end = x + room;
    for (; *text != '\0' && x + (PIXEL_TEXT_W - 1) * scale <= end; text++) {
        for (unsigned int row = 0; row < FONT_GLYPH_HEIGHT; row++) {
            const unsigned int bits = font_glyph_row(*text, row);
            for (int column = 0; column < FONT_GLYPH_WIDTH; column++) {
                if ((bits & 1u << (FONT_GLYPH_WIDTH - 1 - column)) != 0) {
                    canvas_fill(c, x + column * scale, y + ((int)row + 1) * scale, scale, scale,
                                color);
                }
            }
        }
        x += PIXEL_TEXT_W * scale;
    }
    return x;
}

int canvas_text_width(struct text_style style, const char *text)
{
    int width = 0;
    for (; *text != '\0'; text++) {
        width += font_advance(style.font, *text, style.size);
    }
    return (width + 63) / 64;
}

int canvas_text_height(struct text_style style)
{
    return font_ascent(style.font, style.size) + font_descent(style.font, style.size);
}
