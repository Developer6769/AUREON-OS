/*
 * user/lib/icons.c - Small pictures. See icons.h.
 */
#include "icons.h"

#include "lib/art/pixel_art.h"

/* A picture's own measure: 24 parts across. */
#define PARTS 24

struct place {
    struct canvas *c;
    int x, y, size;
};

static int at(const struct place *p, int parts)
{
    return (parts * p->size + PARTS / 2) / PARTS;
}

/* A rectangle with round corners, all in parts. */
static void block(const struct place *p, int x, int y, int w, int h, int radius, unsigned int color)
{
    const int left = at(p, x), top = at(p, y);
    canvas_round(
        p->c, (struct rectangle){p->x + left, p->y + top, at(p, x + w) - left, at(p, y + h) - top},
        at(p, radius), color, 255);
}

/* From one color at the top to another at the bottom. */
static void shade(const struct place *p, int x, int y, int w, int h, int radius, unsigned int top,
                  unsigned int low)
{
    const struct rectangle clip = p->c->clip;
    const int first = p->y + at(p, y), last = p->y + at(p, y + h);
    for (int row = first; row < last; row++) {
        p->c->clip = canvas_common(clip, (struct rectangle){p->x, row, p->size, 1});
        block(p, x, y, w, h, radius, canvas_mix(top, low, (row - first) * 255 / (last - first)));
    }
    p->c->clip = clip;
}

static void letters(const struct place *p, const struct font *font, int parts, const char *text,
                    unsigned int color)
{
    const struct text_style style = {font, parts * p->size * 64 / PARTS};
    canvas_text(p->c, style, p->x + (p->size - canvas_text_width(style, text)) / 2,
                p->y + (p->size - canvas_text_height(style)) / 2, p->size, text, color);
}

/* A ring, or with `gap` one that is open at the top. In 1/8 of a part. */
static void ring(const struct place *p, int middle_x, int middle_y, int outer, int inner, int gap,
                 unsigned int color)
{
    const int unit = PARTS * 8;
    for (int y = 0; y < p->size; y++) {
        for (int x = 0; x < p->size; x++) {
            int inside = 0;
            for (int i = 0; i < 16; i++) { /* 4 by 4 spots in the pixel */
                const int dx = ((8 * x + 2 * (i % 4) + 1) * unit) / (8 * p->size) - middle_x;
                const int dy = ((8 * y + 2 * (i / 4) + 1) * unit) / (8 * p->size) - middle_y;
                const int square = dx * dx + dy * dy;
                inside += square <= outer * outer && square >= inner * inner &&
                          !(gap > 0 && dy < 0 && dx > -gap && dx < gap);
            }
            if (inside > 0) {
                canvas_round(p->c, (struct rectangle){p->x + x, p->y + y, 1, 1}, 0, color,
                             inside * 255 / 16);
            }
        }
    }
}

static const char *const *const arts[ICON_PROGRAM] = {
    [ICON_FILES] = ART_FILES,
    [ICON_TERMINAL] = ART_TERMINAL,
    [ICON_CALCULATOR] = ART_CALCULATOR,
    [ICON_TASKS] = ART_TASKS,
    [ICON_PAINT] = ART_THEMES,
    [ICON_NOTEPAD] = ART_EDITOR,
    [ICON_SETTINGS] = ART_GEAR,
    [ICON_TEXT] = ART_FILE,
    [ICON_CALENDAR] = ART_CALENDAR,
    [ICON_MONITOR] = ART_MONITOR,
    [ICON_ABOUT] = ART_ABOUT,
    [ICON_STARFALL] = ART_STARFALL,
    [ICON_WORM] = ART_WORM,
    [ICON_LIFE] = ART_LIFE,
    [ICON_RESTART] = ART_RESTART,
    [ICON_OFF] = ART_POWER,
    [ICON_SHEETS] = ART_SHEETS,
    [ICON_WRITER] = ART_WRITER,
    [ICON_SLIDES] = ART_SLIDES,
};

/* As large as fits with whole pixels, in the middle. */
static void draw_art(const struct place *p, const char *const art[PIXEL_ART_SIZE])
{
    const int scale = p->size < PIXEL_ART_SIZE ? 1 : p->size / PIXEL_ART_SIZE;
    const int off = (p->size - scale * PIXEL_ART_SIZE) / 2;
    for (int row = 0; row < PIXEL_ART_SIZE; row++) {
        for (int column = 0; column < PIXEL_ART_SIZE; column++) {
            const unsigned int color = pixel_art_color(art[row][column]);
            if (color != PIXEL_ART_CLEAR) {
                canvas_fill(p->c, p->x + off + column * scale, p->y + off + row * scale, scale,
                            scale, color);
            }
        }
    }
}

void icon_draw(struct canvas *c, enum icon icon, int x, int y, int size, char letter,
               unsigned int color)
{
    const struct place place = {c, x, y, size}, *p = &place;
    if (canvas_common((struct rectangle){x, y, size, size}, c->clip).w == 0) {
        return;
    }
    if (icon < ICON_PROGRAM) {
        draw_art(p, arts[icon]);
        return;
    }
    switch (icon) {
    default:
        break;
    case ICON_PROGRAM: {
        static const unsigned int colors[] = {0x7a5cd0, 0x2f8f6f, 0xb8543a, 0x3a6fc0, 0x9a4a90};
        const char text[2] = {letter >= 'a' && letter <= 'z' ? (char)(letter - 32) : letter, '\0'};
        const unsigned int below = colors[(unsigned char)letter % 5];
        shade(p, 1, 1, 22, 22, 5, canvas_mix(below, 0xffffff, 50), below);
        letters(p, &font_ui_bold, 14, text, 0xffffff);
        break;
    }
    case ICON_POWER:
        ring(p, 96, 104, 68, 52, 28, color);
        block(p, 11, 3, 2, 10, 1, color);
        break;
    case ICON_THEME: {
        ring(p, 96, 96, 76, 62, 0, color);
        const struct rectangle clip = c->clip;
        c->clip = canvas_common(clip, (struct rectangle){x, y, size / 2, size});
        ring(p, 96, 96, 70, 0, 0, color);
        c->clip = clip;
        break;
    }
    case ICON_SEARCH:
        ring(p, 80, 80, 60, 46, 0, color);
        for (int i = 0; i < 7; i++) {
            block(p, 15 + i, 15 + i, 2, 2, 1, color);
        }
        break;
    case ICON_NETWORK:
        /* A screen with a cable. */
        block(p, 3, 4, 18, 12, 2, color);
        block(p, 5, 6, 14, 8, 1, canvas_mix(color, 0x808080, 200));
        block(p, 11, 16, 2, 3, 0, color);
        block(p, 6, 19, 12, 2, 1, color);
        break;
    }
}
