/*
 * user/apps/calendar.c - Calendar: a month, with today marked. The arrows, the
 * wheel and the buttons go to another month, Home back to this one.
 */
#include "lib/time/calendar.h"
#include "app.h"
#include "lib/text/key_codes.h"

#define YEAR_FIRST 1583 /* the first whole one of this calendar */
#define YEAR_LAST  9999

static int today_year, today_month, today_day; /* 0: the clock is not set */
static int year = 2000, month = 1;             /* seen */

static void look_at_clock(void)
{
    char text[64]; /* 2026-12-30 20:15:00 EET */
    const long size = read_file("/proc/date", text, sizeof text - 1);
    today_year = today_month = today_day = 0;
    if (size < 19) {
        return;
    }
    text[4] = text[7] = text[10] = '\0';
    const long y = parse_number(text), m = parse_number(text + 5), d = parse_number(text + 8);
    if (y >= YEAR_FIRST && y <= YEAR_LAST && m >= 1 && m <= 12 && d >= 1 && d <= 31) {
        today_year = (int)y;
        today_month = (int)m;
        today_day = (int)d;
    }
}

static void go_to_today(void)
{
    if (today_year != 0) {
        year = today_year;
        month = today_month;
    }
}

static void go(int months)
{
    const int at = year * 12 + month - 1 + months;
    if (at >= YEAR_FIRST * 12 && at < (YEAR_LAST + 1) * 12) {
        year = at / 12;
        month = at % 12 + 1;
    }
}

static void centered(struct app *a, struct text_style style, struct rectangle r, const char *text,
                     unsigned int color)
{
    app_text(a, style, r.x + (r.w - canvas_text_width(style, text)) / 2,
             r.y + (r.h - canvas_text_height(style)) / 2, r.w, text, color);
}

static void page(struct app *a)
{
    if (a->tick) {
        look_at_clock();
    }
    canvas_fill(&a->canvas, 0, 0, a->width, 48, a->colors->panel);
    if (app_button(a, (struct rectangle){12, 7, 40, 34}, "<", APP_BUTTON) ||
        a->key == KEY_CODE_LEFT || a->key == KEY_CODE_PAGE_UP || a->wheel < 0) {
        go(-1);
    }
    if (app_button(a, (struct rectangle){58, 7, 40, 34}, ">", APP_BUTTON) ||
        a->key == KEY_CODE_RIGHT || a->key == KEY_CODE_PAGE_DOWN || a->wheel > 0) {
        go(1);
    }
    if (a->key == KEY_CODE_UP || a->key == KEY_CODE_DOWN) {
        go(a->key == KEY_CODE_UP ? -12 : 12);
    }
    if (app_button(a, (struct rectangle){a->width - 92, 7, 80, 34}, "Today", APP_BUTTON) ||
        a->key == KEY_CODE_HOME) {
        go_to_today();
    }
    char title[32], *end = app_add(title, title + sizeof title, calendar_month_name(month));
    app_number(app_add(end, title + sizeof title, " "), (unsigned long)year);
    app_text(a, app_large, 116, 8, a->width - 216, title, a->colors->text);

    static const char *const days[] = {"Su", "Mo", "Tu", "We", "Th", "Fr", "Sa"};
    const int w = (a->width - 24) / 7, top = 86, h = (a->height - top - 10) / 6;
    for (int i = 0; i < 7; i++) {
        centered(a, app_bold, (struct rectangle){12 + i * w, 56, w, 26}, days[i],
                 a->colors->accent);
    }
    const int first = calendar_weekday(year, month, 1);
    for (int day = 1; day <= calendar_days_in_month(year, month); day++) {
        const int at = first + day - 1;
        const struct rectangle r = {14 + at % 7 * w, top + at / 7 * h, w - 4, h - 4};
        const int today = day == today_day && month == today_month && year == today_year;
        canvas_round(&a->canvas, r, 6, today ? a->colors->accent : a->colors->panel, 255);
        char number[24];
        app_number(number, (unsigned long)day);
        centered(a, today ? app_bold : app_plain, r, number,
                 today                        ? a->colors->on_accent
                 : at % 7 == 0 || at % 7 == 6 ? a->colors->dim
                                              : a->colors->text);
    }
}

int main(void)
{
    look_at_clock();
    go_to_today();
    return app_run("Calendar", page);
}
