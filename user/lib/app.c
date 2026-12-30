/*
 * user/lib/app.c - What desk's applications share. See app.h.
 */
#include "app.h"

#include "lib/art/aurora.h"
#include "lib/text/key_codes.h"

const struct text_style app_plain = {&font_ui, 14 * 64}, app_bold = {&font_ui_bold, 14 * 64},
                        app_small = {&font_ui, 12 * 64}, app_large = {&font_ui, 24 * 64},
                        app_fixed = {&font_mono, 983}; /* 9 by 18 */

/* The accent of the dark one is the theme's. */
static const struct app_colors light = {0xffffff, 0xf0f2f8, 0xffffff, 0xc4cad8, 0x161a2a,
                                        0x5a6280, 0x2f6fd8, 0xffffff, 0xe2e8f6, 0xc4d8f8};
static struct app_colors night = {0x161a2a, 0x1a1f34, 0x0d1020, 0x363e58, 0xe8ecf4,
                                  0x8088a8, 0x34e6a0, 0x0b0e1e, 0x242b48, 0x2c5aa8};

/* The compiler calls these for large variables, and there is no C library. */
void *memset(void *to, int value, size_t size);
void *memcpy(void *restrict to, const void *restrict from, size_t size);

void *memset(void *to, int value, size_t size)
{
    for (size_t i = 0; i < size; i++) {
        ((unsigned char *)to)[i] = (unsigned char)value;
    }
    return to;
}

void *memcpy(void *restrict to, const void *restrict from, size_t size)
{
    for (size_t i = 0; i < size; i++) {
        ((unsigned char *)to)[i] = ((const unsigned char *)from)[i];
    }
    return to;
}

/* What page() asked app_over() for, so that moving the mouse inside one place
 * needs no drawing. */
#define PLACES_MAX 160
static struct rectangle places[PLACES_MAX];
static int place_count, place_was;

static int in(struct rectangle r, int x, int y)
{
    return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

static int place_at(int x, int y)
{
    int i = place_count - 1;
    while (i >= 0 && !in(places[i], x, y)) {
        i--;
    }
    return i;
}

static void take_size(struct app *a)
{
    const int w = a->window->width, h = a->window->height;
    a->width = w < 1 ? 1 : w > WINDOW_WIDTH_MAX ? WINDOW_WIDTH_MAX : w;
    a->height = h < 1 ? 1 : h > WINDOW_HEIGHT_MAX ? WINDOW_HEIGHT_MAX : h;
    const int theme = a->window->wallpaper;
    night.accent = aurora_themes[theme >= 0 && theme < AURORA_THEMES ? theme : 0].accent;
    a->colors = a->window->dark ? &night : &light;
}

static void no_input(struct app *a)
{
    a->pressed = a->twice = a->right = a->wheel = a->key = a->tick = a->closing = 0;
}

/* The next input that means something; 0 when the window is gone. */
static int next_input(struct app *a)
{
    static unsigned long last_time;
    static int last_x, last_y, buttons;
    struct window_memory *w = a->window;
    struct window_input input;
    no_input(a);
    for (;;) {
        if (!window_wait(w, &input)) {
            return 0;
        }
        switch (input.key) {
        case WINDOW_CHANGED:
            take_size(a);
            return 1;
        case WINDOW_TICK:
            a->tick = 1;
            return 1;
        case WINDOW_CLOSE:
            a->closing = 1;
            return 1;
        case WINDOW_MOUSE:
            break;
        default:
            a->key = input.key;
            return 1;
        }
        a->x = input.x;
        a->y = input.y;
        a->wheel = input.wheel;
        const int went_down = input.buttons & ~buttons, same = input.buttons == buttons;
        buttons = input.buttons;
        a->held = buttons & 1;
        a->right = (went_down & 2) != 0;
        if ((went_down & 1) != 0) {
            const unsigned long now = time_ms();
            const int dx = a->x - last_x, dy = a->y - last_y;
            a->pressed = 1;
            a->twice = now - last_time < 500 && dx * dx + dy * dy < 25;
            last_time = a->twice ? 0 : now;
            last_x = a->x;
            last_y = a->y;
        }
        if (!same || a->wheel != 0) {
            return 1;
        }
        const int more = __atomic_load_n(&w->head, __ATOMIC_ACQUIRE) != w->tail;
        if (more || (!a->held && place_at(a->x, a->y) == place_was)) {
            continue; /* only moved: the last place counts */
        }
        return 1;
    }
}

static void draw_page(struct app *a)
{
    a->canvas.clip = (struct rectangle){0, 0, a->width, a->height};
    canvas_fill(&a->canvas, 0, 0, a->width, a->height, a->colors->page);
    place_count = 0;
    a->page(a);
    place_was = place_at(a->x, a->y);
}

int app_run(const char *name, void (*page)(struct app *a))
{
    static struct app a;
    a.window = window_open_as(WINDOW_OPENED | WINDOW_APP);
    if (a.window == NULL) {
        print(name);
        print(": needs a window: start it in desk\n");
        return 1;
    }
    a.page = page;
    a.canvas = (struct canvas){
        .pixels = &a.window->pixels[0][0], .width = WINDOW_WIDTH_MAX, .height = WINDOW_HEIGHT_MAX};
    a.x = a.y = -1;
    window_ask(a.window, "title ", name);
    take_size(&a);
    draw_page(&a);
    window_show();
    while (!a.ended && next_input(&a)) {
        const int moved =
            !a.pressed && !a.right && a.wheel == 0 && a.key == 0 && !a.tick && !a.closing;
        const int closing = a.closing;
        if (closing) {
            a.ended = 1; /* unless app_stay() */
        }
        draw_page(&a);
        if (!moved && !a.ended) {
            no_input(&a);
            draw_page(&a);
        }
        window_show();
    }
    return 0;
}

void app_stay(struct app *a)
{
    a->ended = 0;
    window_ask(a->window, "stay", "");
}

int app_over(struct app *a, struct rectangle r)
{
    if (place_count < PLACES_MAX) {
        places[place_count++] = r;
    }
    return in(r, a->x, a->y);
}

void app_text(struct app *a, struct text_style style, int x, int y, int room, const char *text,
              unsigned int color)
{
    (void)canvas_text(&a->canvas, style, x, y, room, text, color);
}

static void draw_face(struct app *a, struct rectangle r, int over, enum app_look look)
{
    const struct app_colors *c = a->colors;
    if (look == APP_BUTTON) {
        canvas_round(&a->canvas, r, 5, c->border, 255);
        r = (struct rectangle){r.x + 1, r.y + 1, r.w - 2, r.h - 2};
    }
    const unsigned int face = look == APP_ACCENT ? c->accent : look == APP_BUTTON ? c->field : 0;
    if (look != APP_FLAT || over) {
        canvas_round(&a->canvas, r, 5,
                     !over                ? face
                     : look == APP_ACCENT ? canvas_mix(face, c->page, 40)
                                          : c->hover,
                     255);
    }
}

int app_button(struct app *a, struct rectangle r, const char *label, enum app_look look)
{
    const int over = app_over(a, r), w = canvas_text_width(app_plain, label);
    draw_face(a, r, over, look);
    app_text(a, app_plain, r.x + (r.w > w ? (r.w - w) / 2 : 0),
             r.y + (r.h - canvas_text_height(app_plain)) / 2, r.w, label,
             look == APP_ACCENT ? a->colors->on_accent : a->colors->text);
    return over && a->pressed;
}

int app_icon_button(struct app *a, struct rectangle r, enum icon icon, int chosen)
{
    const int over = app_over(a, r);
    if (chosen || over) {
        canvas_round(&a->canvas, r, 5, chosen ? a->colors->chosen : a->colors->hover, 255);
    }
    icon_draw(&a->canvas, icon, r.x + (r.w - 20) / 2, r.y + (r.h - 20) / 2, 20, ' ',
              a->colors->text);
    return over && a->pressed;
}

void app_scroll(struct app *a, struct app_scroll *s, struct rectangle r, int total, int shown)
{
    const int most = total > shown ? total - shown : 0;
    const struct rectangle bar = {r.x + r.w - 12, r.y, 12, r.h};
    if (in(r, a->x, a->y)) {
        s->first += 3 * a->wheel;
    }
    const int length = most == 0 ? r.h : r.h * shown / total < 30 ? 30 : r.h * shown / total;
    const int free_space = r.h - length;
    s->first = s->first < 0 ? 0 : s->first > most ? most : s->first;
    if (most == 0 || free_space <= 0) {
        s->grabbed = 0;
        return;
    }
    int top = r.y + (int)((long)free_space * s->first / most);
    const int over = app_over(a, bar);
    if (over && a->pressed) {
        const int on = a->y >= top && a->y < top + length;
        s->grabbed = 1 + (on ? a->y - top : length / 2); /* beside it: it comes here */
    }
    if (!a->held) {
        s->grabbed = 0;
    } else if (s->grabbed > 0) {
        const long to = a->y - (s->grabbed - 1) - r.y;
        const long first = (to * most + free_space / 2) / free_space;
        s->first = first < 0 ? 0 : first > most ? most : (int)first;
        top = r.y + (int)((long)free_space * s->first / most);
    }
    const int thick = over || s->grabbed > 0 ? 8 : 4;
    canvas_round(&a->canvas, (struct rectangle){bar.x + 10 - thick, top + 2, thick, length - 4},
                 thick / 2, a->colors->dim, 180);
}

void app_field_set(struct app_field *f, const char *text)
{
    copy_string(f->text, text, sizeof f->text);
    f->cursor = (int)strlen(f->text);
    f->from = 0;
}

/* The width of the field's characters from `from` up to `to`. */
static int width_between(const struct app_field *f, int from, int to)
{
    char part[sizeof f->text];
    int n = 0;
    for (; from < to; from++) {
        part[n++] = f->text[from];
    }
    part[n] = '\0';
    return canvas_text_width(app_plain, part);
}

int app_field(struct app *a, struct rectangle r, struct app_field *f, int focused)
{
    const struct app_colors *c = a->colors;
    int length = (int)strlen(f->text), entered = 0;
    const int over = app_over(a, r), room = r.w - 20, key = focused ? a->key : 0;
    if (key == '\n' || key == '\r') {
        entered = 1;
    } else if (key == KEY_CODE_LEFT) {
        f->cursor -= f->cursor > 0;
    } else if (key == KEY_CODE_RIGHT) {
        f->cursor += f->cursor < length;
    } else if (key == KEY_CODE_HOME) {
        f->cursor = 0;
    } else if (key == KEY_CODE_END) {
        f->cursor = length;
    } else if ((key == '\b' && f->cursor > 0) || (key == KEY_CODE_DELETE && f->cursor < length)) {
        f->cursor -= key == '\b';
        for (int i = f->cursor; i < length; i++) {
            f->text[i] = f->text[i + 1];
        }
        length--;
    } else if (key >= ' ' && key < 127 && length + 1 < (int)sizeof f->text) {
        for (int i = length + 1; i > f->cursor; i--) {
            f->text[i] = f->text[i - 1];
        }
        f->text[f->cursor++] = (char)key;
        length++;
    }
    if (focused && over && a->pressed) {
        f->cursor = f->from;
        while (f->cursor < length && width_between(f, f->from, f->cursor + 1) <= a->x - r.x - 6) {
            f->cursor++;
        }
    }
    f->from = f->from > f->cursor ? f->cursor : f->from;
    while (width_between(f, f->from, f->cursor) > room) {
        f->from++;
    }
    const int y = r.y + (r.h - canvas_text_height(app_plain)) / 2;
    canvas_round(&a->canvas, r, 5, focused ? c->accent : c->border, 255);
    canvas_round(&a->canvas, (struct rectangle){r.x + 1, r.y + 1, r.w - 2, r.h - 2 - focused}, 4,
                 c->field, 255);
    app_text(a, app_plain, r.x + 10, y, room, f->text + f->from, c->text);
    if (focused) {
        canvas_fill(&a->canvas, r.x + 10 + width_between(f, f->from, f->cursor), y, 1,
                    canvas_text_height(app_plain), c->text);
    }
    return entered;
}

int app_question(struct app *a, const char *title, const char *text, struct app_field *f,
                 const char *const answers[], int count)
{
    int answer = -2, focus = 0;
    a->held = 0;
    no_input(a);
    while (answer == -2) {
        /* The page as it is, without this input, and the question over it. */
        const struct app input = *a;
        no_input(a);
        a->x = a->y = -1;
        draw_page(a);
        a->x = input.x;
        a->y = input.y;
        a->pressed = input.pressed;
        a->key = input.key;
        const struct rectangle all = {0, 0, a->width, a->height};
        const int w = a->width < 420 ? a->width - 20 : 400, h = f != NULL ? 190 : 150;
        const struct rectangle r = {(a->width - w) / 2, (a->height - h) / 2, w, h};
        canvas_round(&a->canvas, all, 0, 0x000000, 90);
        place_count = 0;
        canvas_shadow(&a->canvas, (struct rectangle){r.x, r.y + 6, r.w, r.h}, 24, 110);
        canvas_round(&a->canvas, r, 8, a->colors->border, 255);
        canvas_round(&a->canvas, (struct rectangle){r.x + 1, r.y + 1, r.w - 2, r.h - 2}, 7,
                     a->colors->panel, 255);
        app_text(a, app_bold, r.x + 20, r.y + 18, w - 40, title, a->colors->text);
        app_text(a, app_plain, r.x + 20, r.y + 48, w - 40, text, a->colors->dim);
        if (a->key == '\t') {
            focus = (focus + 1) % count;
        }
        if (f != NULL && app_field(a, (struct rectangle){r.x + 20, r.y + 78, w - 40, 32}, f, 1)) {
            answer = focus;
        }
        const int button = (w - 40 - 10 * (count - 1)) / count;
        for (int i = 0; i < count; i++) {
            const struct rectangle b = {r.x + 20 + i * (button + 10), r.y + h - 48, button, 32};
            if (app_button(a, b, answers[i], i == focus ? APP_ACCENT : APP_BUTTON)) {
                answer = i;
            }
        }
        if (a->key == 27) {
            answer = -1;
        } else if (a->key == '\n' || a->key == '\r') {
            answer = focus;
        }
        place_was = place_at(a->x, a->y);
        window_show();
        if (answer == -2 && !next_input(a)) {
            exit(0); /* the window is gone */
        }
    }
    no_input(a);
    return answer;
}

char *app_number(char *out, unsigned long number)
{
    char digits[20];
    int n = 0;
    do {
        digits[n++] = (char)('0' + number % 10);
        number /= 10;
    } while (number != 0);
    while (n > 0) {
        *out++ = digits[--n];
    }
    *out = '\0';
    return out;
}

char *app_add(char *out, const char *end, const char *text)
{
    while (*text != '\0' && out + 1 < end) {
        *out++ = *text++;
    }
    *out = '\0';
    return out;
}
