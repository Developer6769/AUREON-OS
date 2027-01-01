/*
 * user/lib/rich_view.c - See rich_view.h.
 */
#include "rich_view.h"

#include "lib/text/key_codes.h"

#define KEY_BOLD      ('B' - '@')
#define KEY_UNDERLINE ('U' - '@')
#define KEY_UNDO      ('Z' - '@')
#define KEY_REDO      ('Y' - '@')

static const char no_room[] = "There is no room for more.";

/* What was copied here, with its looks. */
static char copied_text[WINDOW_CLIP_MAX];
static uint8_t copied_look[WINDOW_CLIP_MAX];
static size_t copied_length;

static struct text_style style_of(unsigned int look, enum rich_kind kind, int size)
{
    static const struct font *const fonts[] = {&font_ui, &font_ui_bold, &font_ui_italic,
                                               &font_ui_bold_italic};
    static const int parts[] = {16, 27, 21, 16, 16, 16}; /* of 16 */
    const bool heading = kind >= RICH_H1 && kind <= RICH_H3;
    return (struct text_style){fonts[(look | (heading ? RICH_BOLD : 0)) & 3],
                               size * parts[kind] / 16};
}

static int advance(char c, unsigned int look, enum rich_kind kind, int size)
{
    const struct text_style style = style_of(look & 3, kind, size);
    return font_advance(style.font, c, style.size);
}

/* How far to the right the paragraph's text is, in pixels. */
static int indent(const struct rich_view *v, enum rich_kind kind)
{
    return kind >= RICH_BULLET ? v->size * 7 / 4 / 64 : 0;
}

void rich_view_reset(struct rich_view *v)
{
    v->anchor = v->pen = v->goal = -1;
    v->typing = false;
}

int rich_view_rows(struct rich_view *v, size_t from, size_t to)
{
    const int em = v->size / 64;
    int y = 0, number = 0;
    v->count = 0;
    while (from < to) {
        const enum rich_kind kind = rich_kind(v->text, from);
        const int high = canvas_text_height(style_of(0, kind, v->size));
        number = kind == RICH_NUMBER ? number + 1 : 0;
        if (v->count > 0 && kind >= RICH_H1 && kind <= RICH_H3) {
            y += em / 2;
        }
        bool first = true;
        do {
            v->rows[v->count++] = (struct rich_row){(unsigned int)from, y, first ? number : 0};
            from = rich_row(v->text, from, (v->w - indent(v, kind)) * 64L, advance, v->size);
            y += high;
            first = false;
        } while (v->text->text[from - 1] != '\n');
        y += kind >= RICH_BULLET ? em / 6 : em * 2 / 5;
    }
    v->rows[v->count] = (struct rich_row){(unsigned int)from, y, 0};
    return y;
}

static int row_of(const struct rich_view *v, size_t at)
{
    int low = 0, high = v->count - 1;
    while (low < high) {
        const int middle = (low + high + 1) / 2;
        if (v->rows[middle].at <= at) {
            low = middle;
        } else {
            high = middle - 1;
        }
    }
    return low;
}

/* How far into the row the character `at` is, in 1/64 pixel. */
static int width_to(const struct rich_view *v, int row, size_t at)
{
    const enum rich_kind kind = rich_kind(v->text, v->rows[row].at);
    int width = 64 * indent(v, kind);
    for (size_t i = v->rows[row].at; i < at && v->text->text[i] != '\n'; i++) {
        width += advance(v->text->text[i], v->text->look[i], kind, v->size);
    }
    return width;
}

/* The character that is nearest to `x`, in 1/64 pixel, in the row. */
static size_t character_at(const struct rich_view *v, int row, int x)
{
    const size_t end = v->rows[row + 1].at - 1; /* its '\n', or the last one before the next row */
    const enum rich_kind kind = rich_kind(v->text, v->rows[row].at);
    int width = 64 * indent(v, kind);
    size_t at = v->rows[row].at;
    for (; at < end; at++) {
        const int w = advance(v->text->text[at], v->text->look[at], kind, v->size);
        if (width + w / 2 > x) {
            break;
        }
        width += w;
    }
    return at;
}

void rich_view_cursor(const struct rich_view *v, int *top, int *low)
{
    const int row = row_of(v, v->text->cursor);
    *top = v->rows[row].y;
    *low = v->rows[row + 1].y;
}

bool rich_view_chosen(const struct rich_view *v, size_t *from, size_t *to)
{
    const size_t cursor = v->text->cursor, other = v->anchor < 0 ? cursor : (size_t)v->anchor;
    *from = other < cursor ? other : cursor;
    *to = other < cursor ? cursor : other;
    return *from != *to;
}

/* ---- Drawing ---------------------------------------------------------------------- */

static void draw_row(struct app *a, const struct rich_view *v, int row, size_t from, size_t to)
{
    const struct rich *t = v->text;
    const size_t start = v->rows[row].at, end = v->rows[row + 1].at;
    const enum rich_kind kind = rich_kind(t, start);
    const struct text_style plain = style_of(0, kind, v->size);
    const int y = v->y + v->rows[row].y, high = canvas_text_height(plain);
    const int line = y + font_ascent(plain.font, plain.size), in = indent(v, kind);
    const unsigned int color = kind == RICH_H2 || kind == RICH_H3 ? v->accent : v->color;
    if (from < end && to > start) { /* the end of a paragraph is seen as a small piece */
        const int left = width_to(v, row, from > start ? from : start) / 64;
        const int right = width_to(v, row, to < end ? to : end) / 64 +
                          (to >= end && t->text[end - 1] == '\n' ? v->size / 3 / 64 : 0);
        canvas_fill(&a->canvas, v->x + left, y, right - left, high, v->chosen);
    }
    if (v->rows[row].number > 0) {
        char text[24];
        app_add(app_number(text, (unsigned long)v->rows[row].number), text + sizeof text, ".");
        const int w = canvas_text_width(plain, text);
        canvas_text(&a->canvas, plain, v->x + in - w - v->size / 3 / 64, y, w + 1, text, v->accent);
    } else if (kind == RICH_BULLET && (start == 0 || t->text[start - 1] == '\n')) {
        const int dot = v->size / 3 / 64 < 2 ? 2 : v->size / 3 / 64;
        canvas_round(&a->canvas,
                     (struct rectangle){v->x + in / 2, y + (high - dot) / 2 + 1, dot, dot}, dot / 2,
                     v->accent, 255);
    }
    int at = 64 * in;
    for (size_t i = start; i < end && t->text[i] != '\n'; i++) {
        const struct text_style style = style_of(t->look[i] & 3, kind, v->size);
        const int next = at + font_advance(style.font, t->text[i], style.size);
        const int x = v->x + (at + 32) / 64;
        canvas_char(&a->canvas, style, x, y, t->text[i], color);
        if ((t->look[i] & RICH_UNDERLINE) != 0) {
            const int thick = style.size / 14 / 64 < 1 ? 1 : style.size / 14 / 64;
            canvas_fill(&a->canvas, x, line + thick + 1, v->x + (next + 32) / 64 - x, thick, color);
        }
        at = next;
    }
}

void rich_view_draw(struct app *a, const struct rich_view *v, bool edits)
{
    const struct rectangle clip = a->canvas.clip;
    const size_t cursor = v->text->cursor;
    size_t from = 0, to = 0;
    if (edits) {
        (void)rich_view_chosen(v, &from, &to);
    }
    for (int row = 0; row < v->count; row++) {
        if (v->y + v->rows[row + 1].y > clip.y && v->y + v->rows[row].y < clip.y + clip.h) {
            draw_row(a, v, row, from, to);
        }
    }
    if (edits) {
        const int row = row_of(v, cursor);
        const struct text_style style = style_of(0, rich_kind(v->text, v->rows[row].at), v->size);
        canvas_fill(&a->canvas, v->x + width_to(v, row, cursor) / 64, v->y + v->rows[row].y, 2,
                    canvas_text_height(style), v->accent);
    }
}

/* ---- Editing ---------------------------------------------------------------------- */

/* The look of a letter typed at the cursor. */
static unsigned int pen(const struct rich_view *v)
{
    const struct rich *t = v->text;
    size_t from, to;
    if (v->pen >= 0) {
        return (unsigned int)v->pen;
    }
    const bool chosen = rich_view_chosen(v, &from, &to);
    const size_t at = chosen || from == rich_start(t, from) ? from : from - 1;
    return t->text[at] == '\n' ? 0 : t->look[at];
}

static const char *put(struct rich_view *v, const char *text, const uint8_t *look, size_t n,
                       unsigned int bits)
{
    size_t from, to;
    (void)rich_view_chosen(v, &from, &to);
    if (!rich_put(v->text, from, to, text, look, n, bits)) {
        return no_room;
    }
    v->anchor = -1;
    return NULL;
}

static const char *copy(struct app *a, struct rich_view *v, bool cut)
{
    size_t from, to;
    if (!rich_view_chosen(v, &from, &to)) {
        return NULL;
    }
    if (!app_copy(a, v->text->text + from, to - from)) {
        return "Too much to copy: 64 KB at most.";
    }
    copied_length = to - from;
    for (size_t i = 0; i < copied_length; i++) {
        copied_text[i] = v->text->text[from + i];
        copied_look[i] = v->text->look[from + i];
    }
    return cut ? put(v, "", NULL, 0, 0) : NULL;
}

static const char *paste(struct app *a, struct rich_view *v)
{
    const char *text;
    const size_t length = app_copied(a, &text);
    bool own = length == copied_length;
    for (size_t i = 0; i < length && own; i++) {
        own = text[i] == copied_text[i];
    }
    return put(v, own ? copied_text : text, own ? copied_look : NULL, length, pen(v));
}

static void toggle(struct rich_view *v, unsigned int bit)
{
    size_t from, to;
    if (rich_view_chosen(v, &from, &to)) {
        rich_begin(v->text);
        rich_toggle(v->text, from, to, bit);
    } else {
        v->pen = (int)(pen(v) ^ bit);
    }
}

/* Where an arrow or the like takes the cursor. */
static size_t moved(struct rich_view *v, int key, int page)
{
    const struct rich *t = v->text;
    const int row = row_of(v, t->cursor);
    const size_t first = v->rows[0].at, end = v->rows[v->count].at;
    int to = row;
    switch (key) {
    case KEY_CODE_LEFT:
        return t->cursor - (t->cursor > 0);
    case KEY_CODE_RIGHT:
        return t->cursor + (t->cursor + 1 < t->size);
    case KEY_CODE_HOME:
        return v->rows[row].at;
    case KEY_CODE_END:
        return v->rows[row + 1].at - 1;
    case KEY_CODE_UP:
        to = row - 1;
        break;
    case KEY_CODE_DOWN:
        to = row + 1;
        break;
    case KEY_CODE_PAGE_UP:
        while (to > 0 && v->rows[row].y - v->rows[to].y < page) {
            to--;
        }
        break;
    default:
        while (to < v->count - 1 && v->rows[to].y - v->rows[row].y < page) {
            to++;
        }
        break;
    }
    /* Past the rows there are, such as a slide's, is the next part of the text. */
    if (to < 0) {
        return first > 0 ? first - 1 : 0;
    }
    if (to >= v->count) {
        return end < t->size ? end : end - 1;
    }
    v->goal = v->goal < 0 ? width_to(v, row, t->cursor) : v->goal;
    return character_at(v, to, v->goal);
}

const char *rich_view_key(struct app *a, struct rich_view *v, int page)
{
    struct rich *t = v->text;
    const int key = a->key;
    const unsigned int look = pen(v);
    size_t from, to;
    const bool chosen = rich_view_chosen(v, &from, &to);
    const bool was_typing = v->typing && !chosen;
    const char *problem = NULL;
    v->typing = false;
    if (key >= KEY_CODE_UP && key <= KEY_CODE_PAGE_DOWN && key != KEY_CODE_DELETE) {
        v->anchor = !a->shift ? -1 : v->anchor < 0 ? (long)t->cursor : v->anchor;
        t->cursor = moved(v, key, page);
        v->pen = -1;
        if (key == KEY_CODE_LEFT || key == KEY_CODE_RIGHT || key == KEY_CODE_HOME ||
            key == KEY_CODE_END) {
            v->goal = -1;
        }
        return NULL;
    }
    v->goal = -1;
    switch (key) {
    case APP_KEY_ALL:
        v->anchor = 0;
        t->cursor = t->size - 1;
        return NULL;
    case APP_KEY_COPY:
        return copy(a, v, false);
    case KEY_UNDO:
    case KEY_REDO:
        rich_view_reset(v);
        return (key == KEY_UNDO ? rich_undo(t) : rich_redo(t)) ? NULL
               : key == KEY_UNDO                               ? "There is nothing to take back."
                                                               : "There is nothing to do again.";
    case KEY_BOLD:
        toggle(v, RICH_BOLD);
        return NULL;
    case KEY_UNDERLINE:
        toggle(v, RICH_UNDERLINE);
        return NULL;
    case APP_KEY_CUT:
        rich_begin(t);
        return copy(a, v, true);
    case APP_KEY_PASTE:
        rich_begin(t);
        problem = paste(a, v);
        v->pen = -1;
        return problem;
    case '\n':
    case '\r':
        rich_begin(t);
        problem = chosen ? put(v, "", NULL, 0, 0) : NULL;
        if (problem == NULL && !rich_enter(t)) {
            problem = no_room;
        }
        v->pen = (int)look;
        return problem;
    case '\b':
    case KEY_CODE_DELETE:
        rich_begin(t);
        if (!chosen) {
            const enum rich_kind kind = rich_kind(t, from);
            if (key == '\b' && kind != RICH_PLAIN && from == rich_start(t, from)) {
                rich_set_kind(t, from, from, kind); /* first it is a list no more */
                return NULL;
            }
            from -= key == '\b' && from > 0;
            to = from + (key == '\b' ? t->cursor - from : from + 1 < t->size);
            (void)rich_put(t, from, to, "", NULL, 0, 0);
        } else {
            problem = put(v, "", NULL, 0, 0);
        }
        v->pen = -1;
        return problem;
    default:
        break;
    }
    if (key != '\t' && (key < ' ' || key >= 127)) {
        return NULL;
    }
    if (!was_typing) {
        rich_begin(t);
    }
    const char letter = (char)key;
    problem = put(v, key == '\t' ? "    " : &letter, NULL, key == '\t' ? 4 : 1, look);
    v->pen = (int)look;
    v->typing = key != ' '; /* a word is a step */
    return problem;
}

static bool is_space(char c)
{
    return c == ' ' || c == '\n';
}

void rich_view_mouse(struct app *a, struct rich_view *v, struct rectangle r)
{
    struct rich *t = v->text;
    const bool inside = a->x >= r.x && a->x < r.x + r.w && a->y >= r.y && a->y < r.y + r.h;
    if (!a->held) {
        v->pointing = false;
    }
    if (!inside || !(a->pressed || (a->held && v->pointing))) {
        return;
    }
    int row = 0;
    while (row + 1 < v->count && v->y + v->rows[row + 1].y <= a->y) {
        row++;
    }
    t->cursor = character_at(v, row, (a->x - v->x) * 64);
    if (a->pressed) {
        const size_t at = t->cursor;
        rich_view_reset(v);
        v->pointing = !a->twice;
        v->anchor = (long)at;
        if (a->twice) { /* a word */
            while (v->anchor > 0 && !is_space(t->text[v->anchor - 1])) {
                v->anchor--;
            }
            while (!is_space(t->text[t->cursor])) {
                t->cursor++;
            }
        }
    }
}

int rich_view_bar(struct app *a, struct rich_view *v, int x, int y, bool headings)
{
    static const struct {
        const char *label;
        int width;
        unsigned int bit; /* or 0, and */
        enum rich_kind kind;
    } buttons[] = {{"Bold", 50, RICH_BOLD, 0},           {"Italic", 54, RICH_ITALIC, 0},
                   {"Underline", 78, RICH_UNDERLINE, 0}, {"List", 46, 0, RICH_BULLET},
                   {"1. 2. 3.", 62, 0, RICH_NUMBER},     {"Title", 50, 0, RICH_H1},
                   {"Heading", 70, 0, RICH_H2},          {"Small", 54, 0, RICH_H3}};
    size_t from, to;
    const bool chosen = rich_view_chosen(v, &from, &to);
    for (int i = 0; i < (headings ? 8 : 5); i++) {
        const unsigned int bit = buttons[i].bit;
        const bool on = bit == 0 ? rich_kind(v->text, v->text->cursor) == buttons[i].kind
                        : chosen ? rich_has(v->text, from, to, bit)
                                 : (pen(v) & bit) != 0;
        const struct rectangle r = {x, y, buttons[i].width, 28};
        if (app_button(a, r, buttons[i].label, on ? APP_BUTTON : APP_FLAT)) {
            v->typing = false;
            if (bit != 0) {
                toggle(v, bit);
            } else {
                rich_begin(v->text);
                rich_set_kind(v->text, from, to, buttons[i].kind);
            }
        }
        x += buttons[i].width + 4;
    }
    return x;
}
