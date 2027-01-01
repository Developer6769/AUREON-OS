/*
 * lib/office/chart.c - See lib/office/chart.h.
 */
#include "lib/office/chart.h"

static enum sheet_kind kind_at(const struct sheet *s, int row, int column)
{
    return s->cells[row][column].value.kind;
}

struct chart chart_read(const struct sheet *s, const struct sheet_range *of)
{
    struct chart c = {.numbers = *of};
    struct sheet_range *n = &c.numbers;
    n->bottom = n->bottom >= s->rows ? s->rows - 1 : n->bottom;
    for (int k = n->left + (n->left < n->right); k <= n->right && n->top < n->bottom; k++) {
        c.named = c.named || kind_at(s, n->top, k) == SHEET_WORDS;
    }
    if (n->left < n->right) {
        c.labeled = c.named && kind_at(s, n->top, n->left) == SHEET_EMPTY;
        for (int i = n->top + c.named; i <= n->bottom; i++) {
            c.labeled = c.labeled || kind_at(s, i, n->left) == SHEET_WORDS;
        }
    }
    n->top += c.named;
    n->left += c.labeled;
    if (n->right - n->left >= CHART_SERIES) {
        c.left_out = n->right - n->left + 1 - CHART_SERIES;
        n->right = n->left + CHART_SERIES - 1;
    }
    for (int i = n->top; i <= n->bottom; i++) {
        for (int k = n->left; k <= n->right; k++) {
            c.count += kind_at(s, i, k) == SHEET_NUMBER;
        }
    }
    return c;
}

/* 1, 2 or 5 and zeros: the first that is not under `least`. */
static struct decimal round_step(struct decimal least)
{
    struct decimal step = {.digits = 1, .power = least.power};
    for (int64_t left = least.digits; left >= 10; left /= 10) {
        step.power++;
    }
    for (int i = 0; decimal_compare(step, least) < 0; i++) {
        step = i % 3 == 1 ? decimal_divide(decimal_multiply(step, decimal_from(5)), decimal_from(2))
                          : decimal_multiply(step, decimal_from(2));
    }
    return step;
}

struct chart_scale chart_scale(const struct sheet *s, const struct chart *c, bool zero)
{
    struct decimal least = decimal_from(0), most = least;
    bool first = !zero;
    for (int i = c->numbers.top; i <= c->numbers.bottom; i++) {
        for (int k = c->numbers.left; k <= c->numbers.right; k++) {
            const struct sheet_value *v = &s->cells[i][k].value;
            if (v->kind == SHEET_NUMBER) {
                least = first || decimal_compare(v->number, least) < 0 ? v->number : least;
                most = first || decimal_compare(v->number, most) > 0 ? v->number : most;
                first = false;
            }
        }
    }
    if (decimal_compare(least, most) == 0) { /* one height: from 0 to it */
        const int sign = least.digits < 0 ? -1 : 1;
        least = sign < 0 ? least : decimal_from(0);
        most = sign < 0 ? decimal_from(0) : most.digits == 0 ? decimal_from(1) : most;
    }
    struct chart_scale scale = {.low = least, .high = most, .steps = 1};
    scale.step = decimal_divide(decimal_subtract(most, least), decimal_from(4));
    if (scale.step.wrong || scale.step.digits == 0) { /* too large to have steps */
        scale.step = decimal_subtract(most, least);
        return scale;
    }
    scale.step = round_step(scale.step);
    struct decimal low =
        decimal_multiply(decimal_round(decimal_divide(least, scale.step), 0), scale.step);
    if (decimal_compare(low, least) > 0) {
        low = decimal_subtract(low, scale.step);
    }
    scale.low = low;
    scale.high = decimal_add(low, scale.step);
    while (scale.steps < 8 && decimal_compare(scale.high, most) < 0) {
        scale.high = decimal_add(scale.high, scale.step);
        scale.steps++;
    }
    return scale;
}

int chart_part(struct decimal value, struct decimal whole, int room)
{
    const struct decimal part =
        decimal_round(decimal_divide(decimal_multiply(value, decimal_from(room)), whole), 0);
    int64_t pixels = part.digits;
    for (int i = 0; i < part.power && pixels < room; i++) {
        pixels *= 10;
    }
    return part.wrong || pixels < 0 ? 0 : pixels > room ? room : (int)pixels;
}

int chart_place(const struct chart_scale *scale, struct decimal value, int room)
{
    return chart_part(decimal_subtract(value, scale->low),
                      decimal_subtract(scale->high, scale->low), room);
}
