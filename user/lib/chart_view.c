/*
 * user/lib/chart_view.c - See chart_view.h.
 */
#include "chart_view.h"

#define TURN   65536 /* all around */
#define SLICES CHART_SERIES

/* Told apart also by those who do not see all colors, next to each other in this order. */
static const unsigned int lights[CHART_SERIES] = {0x257de0, 0xf47230, 0x00b894,
                                                  0xf2a600, 0xee7fac, 0x008a17},
                          darks[CHART_SERIES] = {0x338ced, 0xe76624, 0x00a888,
                                                 0xd28e05, 0xe24d8b, 0x0aac23};

static unsigned int color_of(const struct app *a, int series)
{
    return (a->window->dark ? darks : lights)[series];
}

static void dot(struct app *a, int x, int y, int size, unsigned int color)
{
    canvas_round(&a->canvas, (struct rectangle){x - size / 2, y - size / 2, size, size}, size / 2,
                 color, 255);
}

/* Two pixels thick. */
static void line(struct app *a, int x0, int y0, int x1, int y1, unsigned int color)
{
    const long dx = x1 - x0, dy = y1 - y0, square = dx * dx + dy * dy;
    long length = 0; /* in 1/16 pixel */
    for (long step = 1 << 15; step > 0; step /= 2) {
        length += (length + step) * (length + step) <= 256 * square ? step : 0;
    }
    const int left = x0 < x1 ? x0 : x1, top = y0 < y1 ? y0 : y1;
    const struct rectangle box =
        canvas_common((struct rectangle){left, top - 2, (int)(dx < 0 ? -dx : dx) + 1,
                                         (int)(dy < 0 ? -dy : dy) + 5},
                      a->canvas.clip);
    for (int y = box.y; y < box.y + box.h && length > 0; y++) {
        for (int x = box.x; x < box.x + box.w; x++) {
            const long cross = (x - x0) * dy - (y - y0) * dx;
            const long away = (cross < 0 ? -cross : cross) * 256 / length; /* 1/16 pixel */
            if (away < 24) {
                canvas_round(&a->canvas, (struct rectangle){x, y, 1, 1}, 0, color,
                             away <= 8 ? 255 : (int)(24 - away) * 255 / 16);
            }
        }
    }
}

/* The name of a row, or of a series if `row` is the one above the numbers. */
static void name_of(const struct sheet *s, const struct chart *c, int row, int column,
                    char out[SHEET_TEXT])
{
    out[0] = '\0';
    if (row < c->numbers.top ? c->named : c->labeled) {
        sheet_show(s, row, column, out);
    } else if (row < c->numbers.top) {
        app_add(out, out + SHEET_TEXT, "Column ");
        sheet_name(0, column, out + strlen(out));
        out[strlen(out) - 1] = '\0'; /* "A1" is A */
    } else {
        app_number(out, (unsigned long)(row - c->numbers.top) + 1);
    }
}

/* `text`, with "..." if it is wider than `room`. */
static void short_text(struct app *a, int x, int y, int room, const char *text, unsigned int color)
{
    char out[SHEET_TEXT + 3];
    copy_string(out, text, SHEET_TEXT);
    for (size_t n = strlen(out); n > 0 && canvas_text_width(app_small, out) > room;) {
        copy_string(out + --n, "...", 4);
    }
    app_text(a, app_small, x, y, room, out, color);
}

/* The series along the top, with their numbers in `row` if that is not -1. */
static void draw_names(struct app *a, const struct sheet *s, const struct chart *c,
                       struct rectangle r, int row)
{
    const int count = c->numbers.right - c->numbers.left + 1;
    const int room = (r.w - (c->left_out > 0 ? 60 : 0)) / count;
    if (c->left_out > 0) { /* there are no more colors */
        char more[16] = "+ ";
        app_add(app_number(more + 2, (unsigned long)c->left_out), more + sizeof more, " more");
        app_text(a, app_small, r.x + r.w - 56, r.y, 57, more, a->colors->dim);
    }
    for (int i = 0; i < count; i++) {
        const int column = c->numbers.left + i, in = count > 1 ? 14 : 0;
        char text[2 * SHEET_TEXT + 4], number[SHEET_TEXT];
        name_of(s, c, c->numbers.top - 1, column, text);
        if (row >= 0) {
            sheet_show(s, row, column, number);
            app_add(app_add(text + strlen(text), text + sizeof text, ": "), text + sizeof text,
                    number);
        }
        if (count > 1) {
            canvas_round(&a->canvas, (struct rectangle){r.x + i * room, r.y + 4, 9, 9}, 2,
                         color_of(a, i), 255);
        }
        text[SHEET_TEXT - 1] = '\0';
        short_text(a, r.x + i * room + in, r.y, room - in - 6, text, a->colors->text);
    }
}

static void draw_column(struct app *a, int x, int w, int from, int to, unsigned int color)
{
    const int top = from < to ? from : to, h = from < to ? to - from : from - to;
    const int radius = w < 8 || h < 4 ? 0 : 4;
    canvas_round(&a->canvas, (struct rectangle){x, top, w, h}, radius, color, 255);
    if (radius > 0) { /* only its end is round */
        canvas_fill(&a->canvas, x, to < from ? from - h / 2 : from, w, h / 2, color);
    }
}

static void draw_axes(struct app *a, const struct sheet *s, const struct chart *c,
                      struct rectangle r, bool lines)
{
    const struct chart_scale scale = chart_scale(s, c, !lines);
    const int rows = c->numbers.bottom - c->numbers.top + 1;
    const int series = c->numbers.right - c->numbers.left + 1;
    char text[SHEET_TEXT];
    int side = 0, widest = 1, hovered = -1;
    struct decimal at = scale.low;
    for (int i = 0; i <= scale.steps; i++, at = decimal_add(at, scale.step)) {
        decimal_format(at, text);
        const int w = canvas_text_width(app_small, text);
        side = w > side ? w : side;
    }
    const struct rectangle plot = {r.x + side + 8, r.y + 28, r.w - side - 8, r.h - 28 - 22};
    const int low = plot.y + plot.h;
    at = scale.low;
    for (int i = 0; i <= scale.steps; i++, at = decimal_add(at, scale.step)) {
        const int y = low - plot.h * i / scale.steps;
        decimal_format(at, text);
        app_text(a, app_small, r.x + side - canvas_text_width(app_small, text), y - 8, side + 1,
                 text, a->colors->dim);
        canvas_fill(&a->canvas, plot.x, y, plot.w, 1,
                    at.digits == 0 ? a->colors->dim : a->colors->border);
    }
    for (int i = 0; i < rows; i++) {
        name_of(s, c, c->numbers.top + i, c->numbers.left - 1, text);
        const int w = canvas_text_width(app_small, text) + 8;
        widest = w > widest ? w : widest;
    }
    widest = widest > 90 ? 90 : widest;
    const int each = (widest * rows + plot.w - 1) / plot.w; /* names that there is room for */
    const int zero = low - chart_place(&scale, decimal_from(0), plot.h);
    for (int i = 0; i < rows; i++) {
        const int row = c->numbers.top + i;
        const int x = plot.x + plot.w * i / rows, w = plot.x + plot.w * (i + 1) / rows - x;
        const struct rectangle band =
            canvas_common((struct rectangle){x, plot.y, w, plot.h}, a->canvas.clip);
        if (rows <= 30 && band.w > 0 && app_over(a, band)) {
            hovered = row;
            if (lines) {
                canvas_fill(&a->canvas, x + w / 2, plot.y, 1, plot.h, a->colors->dim);
            } else {
                canvas_round(&a->canvas, band, 0, a->colors->hover, 160);
            }
        }
        if (i % each == 0) {
            name_of(s, c, row, c->numbers.left - 1, text);
            const int wide = canvas_text_width(app_small, text);
            const int room = plot.w * each / rows - 4, shown = wide < room ? wide : room;
            int from = x + w / 2 - shown / 2;
            from = from + shown > r.x + r.w ? r.x + r.w - shown : from;
            short_text(a, from, low + 5, room, text, a->colors->dim);
        }
        const int gap = w > 6 * series ? 2 : 0;
        int thick = (w * 3 / 4 - gap * (series - 1)) / series;
        thick = thick > 24 ? 24 : thick < 1 ? 1 : thick;
        const int first = x + (w - thick * series - gap * (series - 1)) / 2;
        for (int k = 0; k < series && !lines; k++) {
            const struct sheet_value *v = &s->cells[row][c->numbers.left + k].value;
            if (v->kind == SHEET_NUMBER) {
                draw_column(a, first + k * (thick + gap), thick, zero,
                            low - chart_place(&scale, v->number, plot.h), color_of(a, k));
            }
        }
    }
    for (int k = 0; k < series && lines; k++) {
        int last_x = 0, last_y = 0;
        bool last = false;                     /* an empty cell is a gap */
        for (int pass = 0; pass < 2; pass++) { /* the dots over the lines */
            last = false;
            for (int i = 0; i < rows; i++) {
                const struct sheet_value *v =
                    &s->cells[c->numbers.top + i][c->numbers.left + k].value;
                const int x = plot.x + plot.w * (2 * i + 1) / (2 * rows);
                const int y =
                    v->kind != SHEET_NUMBER ? 0 : low - chart_place(&scale, v->number, plot.h);
                if (pass == 0 && last && v->kind == SHEET_NUMBER) {
                    line(a, last_x, last_y, x, y, color_of(a, k));
                } else if (pass == 1 && rows <= 30 && v->kind == SHEET_NUMBER) {
                    dot(a, x, y, 12, a->colors->page);
                    dot(a, x, y, 8, color_of(a, k));
                }
                last = v->kind == SHEET_NUMBER;
                last_x = x;
                last_y = y;
            }
        }
    }
    draw_names(a, s, c, r, hovered);
}

/* How far around from the top, clockwise, (x, y) is: 0 to TURN. */
static int angle(long x, long y)
{
    const long across = x < 0 ? -x : x, up = y < 0 ? -y : y;
    const bool steep = across > up;
    const long large = steep ? across : up, small = steep ? up : across;
    /* The arc tangent, to a quarter of a degree. */
    const long t = large == 0 ? 0 : small * 4096 / large;
    const long part = t * (8192 + 2847 * (4096 - t) / 4096) / 4096;
    const int turn = (int)(steep ? TURN / 4 - part : part); /* from the line up or down */
    return y <= 0 ? (x >= 0 ? turn : TURN - turn) : (x >= 0 ? TURN / 2 - turn : TURN / 2 + turn);
}

static void draw_pie(struct app *a, const struct sheet *s, const struct chart *c,
                     struct rectangle r)
{
    struct {
        struct decimal number;
        int row, end; /* -1: the other ones; of it, around */
    } slices[SLICES];
    struct decimal sum = decimal_from(0);
    int count = 0, parts = 0;
    for (int pass = 0; pass < 2; pass++) { /* how many there are, and then what */
        for (int row = c->numbers.top; row <= c->numbers.bottom; row++) {
            const struct sheet_value *v = &s->cells[row][c->numbers.left].value;
            if (v->kind != SHEET_NUMBER || v->number.digits <= 0) {
                continue; /* less than nothing is no part */
            }
            if (pass == 0) {
                parts++;
                sum = decimal_add(sum, v->number);
            } else if (count < SLICES - (parts > SLICES)) {
                slices[count].number = v->number;
                slices[count++].row = row;
            } else if (slices[SLICES - 1].row != -1 || count < SLICES) {
                slices[SLICES - 1].number = v->number;
                slices[SLICES - 1].row = -1;
                count = SLICES;
            } else {
                slices[SLICES - 1].number = decimal_add(slices[SLICES - 1].number, v->number);
            }
        }
    }
    char text[SHEET_TEXT];
    name_of(s, c, c->numbers.top - 1, c->numbers.left, text);
    short_text(a, r.x, r.y, r.w, text, a->colors->text);
    if (count == 0 || sum.wrong) {
        app_text(a, app_small, r.x, r.y + 40, r.w, "No parts to show.", a->colors->dim);
        return;
    }
    struct decimal until = decimal_from(0);
    for (int i = 0; i < count; i++) {
        until = decimal_add(until, slices[i].number);
        slices[i].end = i == count - 1 ? TURN : chart_part(until, sum, TURN);
    }
    const int radius = (r.h - 30) / 2, x0 = r.x + radius, y0 = r.y + 26 + radius;
    const struct rectangle box = canvas_common(
        (struct rectangle){x0 - radius, y0 - radius, 2 * radius, 2 * radius}, a->canvas.clip);
    for (int y = box.y; y < box.y + box.h; y++) {
        for (int x = box.x; x < box.x + box.w; x++) {
            unsigned int red = 0, green = 0, blue = 0;
            for (int i = 0; i < 9; i++) { /* 3 by 3 spots in the pixel */
                const long dx = 6 * (x - x0) + 2 * (i % 3) + 1, dy = 6 * (y - y0) + 2 * (i / 3) + 1;
                unsigned int color = a->colors->page;
                if (dx * dx + dy * dy <= 36L * radius * radius) {
                    const int at = angle(dx, dy);
                    int k = 0;
                    while (k < count - 1 && at >= slices[k].end) {
                        k++;
                    }
                    /* A pixel on either side of a line between two is left free. */
                    const long far = dx * dx + dy * dy;
                    const long before = at - (k > 0 ? slices[k - 1].end : 0),
                               after = slices[k].end - at;
                    const long near = before < after ? before : after;
                    /* near / TURN * 2 pi * distance < 6 */
                    const bool gap = count > 1 && near * near * far < 62583L * 62583L;
                    color = gap ? color : color_of(a, k);
                }
                red += color >> 16 & 0xff;
                green += color >> 8 & 0xff;
                blue += color & 0xff;
            }
            canvas_fill(&a->canvas, x, y, 1, 1, red / 9 << 16 | green / 9 << 8 | blue / 9);
        }
    }
    const int x = r.x + 2 * radius + 24;
    for (int i = 0; i < count; i++) {
        const int y = r.y + 30 + i * 24;
        char part[8];
        const int percent = chart_part(slices[i].number, sum, 100);
        app_add(percent == 0 ? app_add(part, part + sizeof part, "<1")
                             : app_number(part, (unsigned long)percent),
                part + sizeof part, "%");
        if (slices[i].row < 0) {
            copy_string(text, "Others", sizeof text);
        } else {
            name_of(s, c, slices[i].row, c->numbers.left - 1, text);
        }
        canvas_round(&a->canvas, (struct rectangle){x, y + 4, 9, 9}, 2, color_of(a, i), 255);
        app_text(a, app_small, x + 16, y, 40, part, a->colors->text);
        short_text(a, x + 54, y, r.x + r.w - x - 54, text, a->colors->dim);
    }
}

void chart_view_draw(struct app *a, const struct sheet *s, enum sheet_chart kind,
                     const struct sheet_range *of, struct rectangle r, bool chosen)
{
    const struct chart c = chart_read(s, of);
    canvas_round(&a->canvas, r, 6, chosen ? a->colors->accent : a->colors->border, 255);
    canvas_round(&a->canvas, (struct rectangle){r.x + 1, r.y + 1, r.w - 2, r.h - 2}, 5,
                 a->colors->page, 255);
    const struct rectangle in = {r.x + 12, r.y + 10, r.w - 24, r.h - 18};
    if (c.count == 0) {
        app_text(a, app_small, in.x, in.y, in.w, "There are no numbers in its cells.",
                 a->colors->dim);
    } else if (kind == SHEET_PIE_CHART) {
        draw_pie(a, s, &c, in);
    } else {
        draw_axes(a, s, &c, in, kind == SHEET_LINE_CHART);
    }
}
