/*
 * user/apps/settings.c - Settings: how the desktop looks, and what the system says
 * about itself.
 */
#include "app.h"
#include "lib/art/aurora.h"

#define SMALL_W 128 /* a tenth of the usual screen */
#define SMALL_H 80

enum section { LOOK, NETWORK, TIME, ABOUT, SECTIONS };

static enum section section;
static char text[4096];

/* What a file in /proc holds, line by line: "name  value" in two columns if
 * `split`. Where the next thing goes is returned. */
static int show_file(struct app *a, const char *path, int x, int y, int split)
{
    const long size = read_file(path, text, sizeof text - 1);
    text[size > 0 ? size : 0] = '\0';
    for (char *line = text; *line != '\0' && y < a->height;) {
        char *end = strchr(line, '\n');
        char *next = end == NULL ? line + strlen(line) : end + 1;
        if (end != NULL) {
            *end = '\0';
        }
        char *value = line;
        while (split && *value != '\0' && *value != ':' && *value != ' ') {
            value++;
        }
        if (split && *value != '\0') {
            *value++ = '\0';
            while (*value == ' ' || *value == ':') {
                value++;
            }
            app_text(a, app_plain, x, y, 130, line, a->colors->dim);
            app_text(a, app_plain, x + 140, y, a->width - x - 150, value, a->colors->text);
        } else {
            app_text(a, app_plain, x, y, a->width - x - 10, line, a->colors->text);
        }
        y += 26;
        line = next;
    }
    return y;
}

static void show_look(struct app *a, int x)
{
    static const char *const names[] = {"Light", "Dark"};
    static const char *const kinds[AURORA_THEMES] = {"0", "1", "2", "3", "4"};
    static unsigned int small[AURORA_THEMES][SMALL_W * SMALL_H];
    static int drawn;
    const int dark = a->window->dark != 0;
    for (int i = 0; i < AURORA_THEMES && !drawn; i++) {
        aurora_draw(small[i], SMALL_W, SMALL_H, 10, (size_t)i);
    }
    drawn = 1;
    app_text(a, app_bold, x, 74, 300, "Colors of the theme", a->colors->text);
    for (int i = 0; i < AURORA_THEMES; i++) {
        const struct rectangle r = {x + i % 3 * 146, 100 + i / 3 * 114, SMALL_W + 6, SMALL_H + 6};
        const int over = app_over(a, r), chosen = a->window->wallpaper == i;
        canvas_round(&a->canvas, r, 3,
                     chosen ? a->colors->accent
                     : over ? a->colors->dim
                            : a->colors->border,
                     255);
        for (int row = 0; row < SMALL_H; row++) {
            for (int column = 0; column < SMALL_W; column++) {
                const int px = r.x + 3 + column, py = r.y + 3 + row;
                if (px < a->width && py < a->height) {
                    a->canvas.pixels[(long)py * a->canvas.width + px] =
                        small[i][row * SMALL_W + column];
                }
            }
        }
        app_text(a, app_small, r.x, r.y + r.h + 4, r.w, aurora_themes[i].name, a->colors->dim);
        if (over && a->pressed) {
            window_ask(a->window, "wallpaper ", kinds[i]);
        }
    }
    app_text(a, app_bold, x, 334, 120, "Inside windows", a->colors->text);
    for (int i = 0; i < 2; i++) {
        const struct rectangle r = {x + 130 + i * 110, 326, 100, 34};
        if (app_button(a, r, names[i], i == dark ? APP_ACCENT : APP_BUTTON)) {
            window_ask(a->window, "theme ", i == 1 ? "dark" : "light");
        }
    }
    app_text(a, app_small, x, 368, a->width - x - 10, "Both are kept in your home folder.",
             a->colors->dim);
}

static void page(struct app *a)
{
    static const char *const names[SECTIONS] = {"Personalization", "Network", "Date and time",
                                                "About"};
    static const enum icon icons[SECTIONS] = {ICON_THEME, ICON_NETWORK, ICON_CALENDAR, ICON_ABOUT};
    canvas_fill(&a->canvas, 0, 0, 200, a->height, a->colors->panel);
    for (int i = 0; i < SECTIONS; i++) {
        const struct rectangle r = {8, 16 + 40 * i, 184, 36};
        const int over = app_over(a, r), chosen = (int)section == i;
        if (chosen || over) {
            canvas_round(&a->canvas, r, 5, chosen ? a->colors->chosen : a->colors->hover, 255);
        }
        icon_draw(&a->canvas, icons[i], r.x + 10, r.y + 8, 20, ' ', a->colors->text);
        app_text(a, app_plain, r.x + 40, r.y + 9, 140, names[i], a->colors->text);
        if (over && a->pressed) {
            section = (enum section)i;
        }
    }
    const int x = 230;
    app_text(a, app_large, x, 20, a->width - x, names[section], a->colors->text);
    int y = 74;
    switch (section) {
    case LOOK:
        show_look(a, x);
        break;
    case NETWORK:
        (void)show_file(a, "/proc/net", x, y, 1);
        break;
    case TIME:
        y = show_file(a, "/proc/date", x, y, 0);
        app_text(a, app_small, x, y + 8, a->width - x - 10,
                 "The time zone is set with `timezone` in the system's own shell.", a->colors->dim);
        break;
    default:
        y = show_file(a, "/proc/version", x, y, 0) + 8;
        y = show_file(a, "/proc/cpuinfo", x, y, 1) + 8;
        (void)show_file(a, "/proc/meminfo", x, y, 1);
        break;
    }
}

int main(void)
{
    return app_run("Settings", page);
}
