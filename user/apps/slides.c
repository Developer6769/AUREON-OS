/*
 * user/apps/slides.c - Slides: a talk, slide by slide. All of them are one text with a
 * look (lib/office/rich.h), in which each title begins a slide; the file is Markdown.
 *
 *   slides [file]
 *
 * Ctrl+P, or the button, shows the slides one at a time over the whole window:
 * the arrows, Space or a click go on, Esc ends it. Otherwise the keys are Writer's;
 * Ctrl+D begins another slide.
 */
#include "document.h"
#include "lib/text/key_codes.h"
#include "rich_view.h"

#define TOP      78
#define LOW      26
#define SIDE     172 /* the small ones at the left */
#define SMALL_W  128
#define SMALL_H  72
#define SMALL_AT (SMALL_H + 14) /* from one to the next */
#define KEY_SHOW ('P' - '@')
#define KEY_MORE ('D' - '@')

static struct rich *text;
static struct rich_view view;
static struct app_scroll scroll;
static bool showing, follow;
static unsigned int *starts; /* of the slides; then the text's size */
static int count, now;       /* the slide with the cursor */

/* Find where each slide begins. */
static void find_slides(void)
{
    count = now = 0;
    for (size_t at = 0; at < text->size; at = rich_end(text, at) + 1) {
        if (at == 0 || rich_kind(text, at) == RICH_H1) {
            now = text->cursor >= at ? count : now;
            starts[count++] = (unsigned int)at;
        }
    }
    starts[count] = (unsigned int)text->size;
}

static const char *load(const char *data, size_t size)
{
    rich_view_reset(&view);
    scroll.first = 0;
    showing = false;
    const char *problem = rich_read(text, data, size);
    if (text->size == 1) {
        text->look[0] = RICH_H1;
    }
    find_slides();
    return problem;
}

static const char *bytes(size_t *size)
{
    static char *out;
    document_give(out);
    *size = rich_write(text, NULL, 0);
    out = document_take(*size + 1);
    return out == NULL ? NULL : (rich_write(text, out, *size), out);
}

static struct document document = {
    .program = "Slides", .ending = ".slides.md", .adds_ending = true, .load = load, .bytes = bytes};

static void say(const char *what)
{
    copy_string(document.message, what == NULL ? "" : what, sizeof document.message);
}

static void go(int slide)
{
    slide = slide < 0 ? 0 : slide >= count ? count - 1 : slide;
    text->cursor = starts[slide];
    rich_view_reset(&view);
    now = slide;
    follow = true;
}

/* Put [from, to) after itself, or the other way round: `middle` begins the second part. */
static bool swap(size_t from, size_t middle, size_t to)
{
    const size_t n = to - from, first = middle - from;
    char *letters = document_take(2 * n);
    if (letters == NULL) {
        return false;
    }
    uint8_t *looks = (uint8_t *)letters + n;
    for (size_t i = 0; i < n; i++) {
        const size_t at = (i + first) % n;
        letters[i] = text->text[from + at];
        looks[i] = text->look[from + at];
    }
    rich_begin(text);
    const bool done = rich_splice(text, from, to, letters, looks, n);
    document_give(letters);
    return done;
}

static void move(int by)
{
    const int to = now + by, first = by < 0 ? to : now;
    if (to < 0 || to >= count) {
        return;
    }
    say(swap(starts[first], starts[first + 1], starts[first + 2]) ? "" : "There is no memory.");
    find_slides();
    /* What was before the first title is no slide of its own any more. */
    go(to);
}

static void add_slide(void)
{
    const uint8_t look = RICH_H1;
    rich_begin(text);
    const bool done = rich_splice(text, starts[now + 1], starts[now + 1], "\n", &look, 1);
    say(done ? "" : "There is no room for more.");
    find_slides();
    go(done ? now + 1 : now);
}

static void delete_slide(void)
{
    const uint8_t look = RICH_H1;
    rich_begin(text);
    (void)rich_splice(text, starts[now], starts[now + 1], "\n", &look, count == 1);
    say("Ctrl+Z brings the slide back.");
    const int was = now;
    find_slides();
    go(was);
}

/* The slide in `r`, in letters that let all of it in, if they are not too small then. */
static void draw_slide(struct app *a, struct rectangle r, int slide, bool edits)
{
    static const unsigned int papers[] = {0xffffff, 0x161a2a}, colors[] = {0x1c2136, 0xf0f2f8};
    const struct rectangle clip = a->canvas.clip;
    const int dark = a->window->dark != 0, room = r.h - 2 * (r.h / 12);
    a->canvas.clip = canvas_common(clip, r);
    canvas_fill(&a->canvas, r.x, r.y, r.w, r.h, papers[dark]);
    canvas_fill(&a->canvas, r.x, r.y, r.w / 64 + 1, r.h, a->colors->accent);
    view.color = colors[dark];
    view.accent = dark ? a->colors->accent : 0x2f6fd8;
    view.chosen = a->colors->chosen;
    view.x = r.x + r.w / 14;
    view.w = r.w - 2 * (r.w / 14);
    view.size = r.w * 64 / 30;
    int high = rich_view_rows(&view, starts[slide], starts[slide + 1]);
    for (int i = 0; i < 6 && high > room; i++) {
        view.size = view.size * 9 / 10;
        high = rich_view_rows(&view, starts[slide], starts[slide + 1]);
    }
    /* One with little on it has it in the middle. */
    view.y = r.y + r.h / 12 + (high < room / 2 ? (room - high) / 3 : 0);
    if (edits) { /* what does not fit is brought into view */
        int top, low;
        rich_view_cursor(&view, &top, &low);
        view.y -= low > room ? low - room : 0;
    }
    rich_view_draw(a, &view, edits);
    a->canvas.clip = clip;
}

/* The largest slide in `r`, in its middle. */
static struct rectangle fitted(struct rectangle r)
{
    const int w = r.w * 9 > r.h * 16 ? r.h * 16 / 9 : r.w, h = w * 9 / 16;
    return (struct rectangle){r.x + (r.w - w) / 2, r.y + (r.h - h) / 2, w, h};
}

static void show(struct app *a)
{
    const int key = a->key;
    if (key == 27 || key == KEY_SHOW) {
        showing = false;
        return;
    }
    if (key == KEY_CODE_LEFT || key == KEY_CODE_UP || key == KEY_CODE_PAGE_UP || key == '\b' ||
        a->right || a->wheel < 0) {
        go(now - 1);
    } else if (key == KEY_CODE_HOME || key == KEY_CODE_END) {
        go(key == KEY_CODE_HOME ? 0 : count - 1);
    } else if (key != 0 || a->pressed || a->wheel > 0) {
        if (now == count - 1) {
            showing = false; /* that was the last one */
            return;
        }
        go(now + 1);
    }
    canvas_fill(&a->canvas, 0, 0, a->width, a->height, 0x000000);
    draw_slide(a, fitted((struct rectangle){0, 0, a->width, a->height}), now, false);
}

static void draw_side(struct app *a, int high)
{
    const int shown = high / SMALL_AT > 0 ? high / SMALL_AT : 1;
    const struct rectangle area = {0, TOP, SIDE, high};
    if (follow) {
        scroll.first = now < scroll.first            ? now
                       : now >= scroll.first + shown ? now - shown + 1
                                                     : scroll.first;
        follow = false;
    }
    app_scroll(a, &scroll, area, count, shown);
    a->canvas.clip = area;
    for (int i = scroll.first; i < count && (i - scroll.first) * SMALL_AT < high; i++) {
        const struct rectangle r = {30, TOP + 4 + (i - scroll.first) * SMALL_AT, SMALL_W, SMALL_H};
        const int over = a->y < TOP + high && app_over(a, r);
        char number[24];
        app_number(number, (unsigned long)i + 1);
        app_text(a, app_small, 24 - canvas_text_width(app_small, number), r.y + 2, 24, number,
                 i == now ? a->colors->accent : a->colors->dim);
        canvas_fill(&a->canvas, r.x - 2, r.y - 2, r.w + 4, r.h + 4,
                    i == now ? a->colors->accent
                    : over   ? a->colors->dim
                             : a->colors->border);
        draw_slide(a, r, i, false);
        if (over && a->pressed) {
            go(i);
        }
    }
    a->canvas.clip = (struct rectangle){0, 0, a->width, a->height};
}

static void type_key(struct app *a)
{
    size_t from, to;
    const int key = a->key == '\r' ? '\n' : a->key;
    const size_t start = starts[now];
    const bool chosen = rich_view_chosen(&view, &from, &to);
    follow = true;
    if (key == KEY_MORE) {
        add_slide();
        return;
    }
    if (key == KEY_CODE_PAGE_UP || key == KEY_CODE_PAGE_DOWN) {
        go(now + (key == KEY_CODE_PAGE_UP ? -1 : 1));
        return;
    }
    if (!chosen && text->cursor == start && (key == '\b' || key == '\n')) {
        return; /* a slide keeps its title */
    }
    say(rich_view_key(a, &view, 1));
    find_slides();
}

static void page(struct app *a)
{
    static const char *const names[] = {"New slide", "Delete", "Move up", "Move down"};
    static const int widths[] = {78, 58, 70, 86};
    const int high = a->height - TOP - LOW > 1 ? a->height - TOP - LOW : 1;
    if (document_stays(a, &document)) {
        return;
    }
    if (showing) {
        show(a);
        if (showing) {
            return;
        }
        a->key = a->pressed = a->right = a->wheel = 0;
    }
    canvas_fill(&a->canvas, 0, 0, a->width, a->height, a->colors->panel);
    const int wanted = document_bar(a);
    int pushed = -1;
    for (int i = 0, x = rich_view_bar(a, &view, 12, 43, false) + 12; i < 4; i++) {
        const struct rectangle r = {x, 43, widths[i], 28};
        pushed = app_button(a, r, names[i], APP_FLAT) ? i : pushed;
        x += widths[i] + 4;
    }
    find_slides(); /* the bar may have made a title */
    const bool shows =
        app_button(a, (struct rectangle){328, 7, 74, 28}, "Show", APP_ACCENT) || a->key == KEY_SHOW;
    if (pushed == 0) {
        add_slide();
    } else if (pushed == 1) {
        delete_slide();
    } else if (pushed > 1) {
        move(pushed == 2 ? -1 : 1);
    }
    const struct rectangle area = {SIDE + 10, TOP, a->width - SIDE - 24, high - 8};
    if (area.w > 64 && area.h > 36) {
        const struct rectangle large = fitted(area);
        draw_slide(a, large, now, true); /* the keys and the mouse need its rows */
        if (wanted < 0 && !shows && a->key != 0) {
            type_key(a);
        }
        rich_view_mouse(a, &view, large);
        draw_slide(a, large, now, true);
    }
    draw_side(a, high);

    char where[60] = "Slide ", *const end = where + sizeof where;
    char *at = app_add(app_number(where + strlen(where), (unsigned long)now + 1), end, " of ");
    app_number(at, (unsigned long)count);
    app_text(a, app_small, 12, a->height - 20, 150, where, a->colors->dim);
    app_text(a, app_small, 180, a->height - 20, a->width - 190, document.message, a->colors->text);
    if (shows) {
        showing = true;
        say("");
    }
    document_do(a, &document, wanted);
}

int main(int argc, char **argv)
{
    text = document_take(sizeof *text);
    view.rows = document_take((RICH_MAX + 1) * sizeof *view.rows);
    starts = document_take((RICH_MAX + 1) * sizeof *starts);
    if (text == NULL || view.rows == NULL || starts == NULL) {
        print("slides: there is no memory\n");
        return 1;
    }
    view.text = text;
    document.modified = &text->modified;
    document_start(&document, argc, argv);
    return app_run("Slides", page);
}
