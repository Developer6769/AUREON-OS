/*
 * user/lib/icons.c - Small pictures. See icons.h.
 */
#include "icons.h"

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

void icon_draw(struct canvas *c, enum icon icon, int x, int y, int size, char letter,
               unsigned int color)
{
    const struct place place = {c, x, y, size}, *p = &place;
    if (canvas_common((struct rectangle){x, y, size, size}, c->clip).w == 0) {
        return;
    }
    switch (icon) {
    case ICON_START: /* AUREON's A */
        shade(p, 1, 1, 22, 22, 6, 0x4fd8c0, 0x3b5bdb);
        letters(p, &font_ui_bold, 17, "A", 0xffffff);
        break;
    case ICON_FILES:
        block(p, 2, 4, 10, 6, 2, 0xd9962a);
        block(p, 2, 6, 20, 14, 2, 0xe0a030);
        shade(p, 2, 9, 20, 12, 2, 0xffd968, 0xf5bb3a);
        break;
    case ICON_TERMINAL:
        shade(p, 1, 3, 22, 18, 3, 0x4a5160, 0x23272f);
        block(p, 1, 3, 22, 3, 1, 0x7b8496);
        letters(p, &font_mono, 11, ">_", 0xffffff);
        break;
    case ICON_CALCULATOR:
        shade(p, 3, 1, 18, 22, 3, 0x5a6472, 0x3a414c);
        block(p, 6, 4, 12, 5, 1, 0x9fe3d0);
        for (int i = 0; i < 9; i++) {
            block(p, 6 + i % 3 * 5, 11 + i / 3 * 4, 3, 3, 1, i == 8 ? 0x4cc2ff : 0xe8ecf2);
        }
        break;
    case ICON_SYSTEM:
        shade(p, 1, 2, 22, 20, 4, 0x3aa0e8, 0x1c5fb0);
        block(p, 5, 13, 3, 5, 1, 0xffffff);
        block(p, 10, 6, 3, 12, 1, 0xffffff);
        block(p, 15, 10, 3, 8, 1, 0xffffff);
        break;
    case ICON_PAINT:
        ring(p, 96, 96, 88, 0, 0, 0xf4ead8);
        ring(p, 68, 60, 18, 0, 0, 0xe04040);
        ring(p, 118, 56, 18, 0, 0, 0x3070e0);
        ring(p, 142, 98, 18, 0, 0, 0x40a040);
        ring(p, 62, 112, 18, 0, 0, 0xe0b020);
        break;
    case ICON_NOTEPAD:
        shade(p, 3, 2, 18, 20, 2, 0x7cc8f5, 0x3a8fd8);
        block(p, 5, 5, 14, 16, 1, 0xffffff);
        for (int i = 0; i < 4; i++) {
            block(p, 7, 8 + 3 * i, i == 3 ? 6 : 10, 1, 0, 0x7a8899);
        }
        break;
    case ICON_SETTINGS:
        shade(p, 1, 1, 22, 22, 5, 0x8a94a6, 0x566072);
        for (int i = 0; i < 3; i++) { /* sliders */
            static const int knobs[] = {13, 6, 11};
            block(p, 5, 6 + 5 * i, 14, 2, 1, 0xc8d0dc);
            block(p, knobs[i], 5 + 5 * i, 4, 4, 2, 0xffffff);
        }
        break;
    case ICON_TEXT:
        block(p, 4, 2, 16, 20, 2, 0x9aa6b6);
        block(p, 5, 3, 14, 18, 1, 0xffffff);
        for (int i = 0; i < 4; i++) {
            block(p, 7, 7 + 3 * i, i == 3 ? 6 : 10, 1, 0, 0x7a8899);
        }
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
    case ICON_NO_NETWORK:
        /* A screen with a cable. */
        block(p, 3, 4, 18, 12, 2, color);
        block(p, 5, 6, 14, 8, 1, canvas_mix(color, 0x808080, 200));
        block(p, 11, 16, 2, 3, 0, color);
        block(p, 6, 19, 12, 2, 1, color);
        if (icon == ICON_NO_NETWORK) {
            for (int i = 0; i < 9; i++) {
                block(p, 14 + i, 13 + i, 2, 2, 1, 0xff6b6b);
                block(p, 22 - i, 13 + i, 2, 2, 1, 0xff6b6b);
            }
        }
        break;
    }
}
