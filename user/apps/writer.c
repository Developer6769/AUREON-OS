/*
 * user/apps/writer.c - Writer: letters, reports and notes with headings, lists, bold,
 * slanted and underlined text on a sheet of paper. The file is Markdown; what of it
 * is understood is in lib/office/rich.h.
 *
 *   writer [file]
 *
 * Ctrl+B bold, Ctrl+U underlined, Ctrl+Z takes back and Ctrl+Y does it again,
 * Ctrl+F finds. The mouse, or Shift and the arrows, choose text; a double click
 * chooses a word.
 */
#include "document.h"
#include "lib/text/key_codes.h"
#include "rich_view.h"

#define TOP       78 /* of the paper */
#define LOW       26 /* the bar at the bottom */
#define PAPER_MAX 760
#define MARGIN    44
#define SCROLL    16 /* pixels that the bar moves by */
#define KEY_FIND  ('F' - '@')

static struct rich *text;
static struct rich_view view = {.size = 16 * 64};
static struct app_scroll scroll;
static struct app_field word;
static bool follow; /* bring the cursor into view */

static const char *load(const char *data, size_t size)
{
    rich_view_reset(&view);
    scroll.first = 0;
    return rich_read(text, data, size);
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
    .program = "Writer", .ending = ".md", .adds_ending = true, .load = load, .bytes = bytes};

static void say(const char *what)
{
    copy_string(document.message, what == NULL ? "" : what, sizeof document.message);
}

static void find(struct app *a)
{
    static const char *const answers[] = {"Find next", "Cancel"};
    if (app_question(a, "Find", "The word:", &word, answers, 2) != 0 || word.text[0] == '\0') {
        return;
    }
    /* From what was found last, if that is still chosen. */
    size_t from, to;
    const bool chosen = rich_view_chosen(&view, &from, &to);
    const size_t at = rich_find(text, chosen ? from : text->cursor + text->size - 1, word.text);
    if (at == text->size) {
        say("It is not in the text.");
        return;
    }
    rich_view_reset(&view);
    view.anchor = (long)at;
    text->cursor = at + strlen(word.text);
    follow = true;
    say("");
}

static void draw_status(struct app *a)
{
    unsigned long words = 0;
    for (size_t i = 0; i < text->size; i++) {
        const bool space = text->text[i] == ' ' || text->text[i] == '\n';
        words += !space && (text->text[i + 1] == ' ' || text->text[i + 1] == '\n');
    }
    char shown[80], *const end = shown + sizeof shown;
    char *at = app_add(app_number(shown, words), end, words == 1 ? " word    " : " words    ");
    app_add(app_number(at, text->size - 1), end, " characters");
    canvas_fill(&a->canvas, 0, a->height - LOW, a->width, LOW, a->colors->panel);
    app_text(a, app_small, 12, a->height - 20, 240, shown, a->colors->dim);
    app_text(a, app_small, 260, a->height - 20, a->width - 270, document.message, a->colors->text);
}

static void show_menu(struct app *a)
{
    static const char *const items[] = {"Cut", "Copy", "Paste", "Choose all", "Take back", "Find"};
    static const int keys[] = {APP_KEY_CUT, APP_KEY_COPY, APP_KEY_PASTE, APP_KEY_ALL, 'Z' - '@'};
    const int item = app_menu(a, items, 6);
    if (item == 5) {
        find(a);
    } else if (item >= 0) {
        a->key = keys[item];
        say(rich_view_key(a, &view, 1));
        a->key = 0;
    }
}

static void page(struct app *a)
{
    const int high = a->height - TOP - LOW > SCROLL ? a->height - TOP - LOW : SCROLL;
    const int paper = a->width - 40 > PAPER_MAX ? PAPER_MAX : a->width - 40;
    const int margin = paper > 400 ? MARGIN : 12;
    const struct rectangle area = {0, TOP, a->width, high};
    const struct rectangle sheet = {(a->width - 12 - paper) / 2, TOP, paper, high};
    if (document_stays(a, &document)) {
        return;
    }
    canvas_fill(&a->canvas, 0, 0, a->width, TOP, a->colors->panel);
    const int wanted = document_bar(a);
    view.color = a->colors->text;
    view.accent = a->colors->accent;
    view.chosen = a->colors->chosen;
    view.x = sheet.x + margin;
    view.w = paper - 2 * margin > 40 ? paper - 2 * margin : 40;
    (void)rich_view_bar(a, &view, 12, 43, true);
    const bool finds =
        app_button(a, (struct rectangle){320, 5, 54, 32}, "Find", APP_FLAT) || a->key == KEY_FIND;
    (void)rich_view_rows(&view, 0, text->size);
    if (wanted < 0 && !finds && a->key != 0) {
        say(rich_view_key(a, &view, high));
        follow = true;
    }
    int length = rich_view_rows(&view, 0, text->size) + 2 * margin;
    if (follow) { /* only then, not for the wheel */
        int top, low;
        rich_view_cursor(&view, &top, &low);
        top += margin;
        low += margin;
        const int first = scroll.first * SCROLL;
        scroll.first = top < first          ? top / SCROLL
                       : low > first + high ? (low - high + SCROLL - 1) / SCROLL
                                            : scroll.first;
        scroll.first = text->cursor == 0 ? 0 : scroll.first;
        follow = false;
    }
    canvas_fill(&a->canvas, 0, TOP, a->width, high, a->colors->panel);
    length = (length + SCROLL - 1) / SCROLL;
    app_scroll(a, &scroll, area, length, high / SCROLL);
    view.y = TOP + margin - scroll.first * SCROLL;
    if (a->x < a->width - 12 && scroll.grabbed == 0) {
        rich_view_mouse(a, &view, (struct rectangle){0, TOP, a->width - 12, high});
    }
    a->canvas.clip = sheet;
    canvas_fill(&a->canvas, sheet.x, TOP, paper, high, a->colors->page);
    canvas_fill(&a->canvas, sheet.x, TOP - scroll.first * SCROLL, paper, 1, a->colors->border);
    rich_view_draw(a, &view, true);
    a->canvas.clip = (struct rectangle){0, 0, a->width, a->height};
    draw_status(a);
    if (a->right && a->y >= TOP && a->y < TOP + high) {
        show_menu(a);
    }
    if (finds) {
        find(a);
    }
    document_do(a, &document, wanted);
}

int main(int argc, char **argv)
{
    text = document_take(sizeof *text);
    view.rows = document_take((RICH_MAX + 1) * sizeof *view.rows);
    if (text == NULL || view.rows == NULL) {
        print("writer: there is no memory\n");
        return 1;
    }
    view.text = text;
    document.modified = &text->modified;
    document_start(&document, argc, argv);
    return app_run("Writer", page);
}
