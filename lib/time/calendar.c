/*
 * lib/time/calendar.c - Gregorian dates. See calendar.h.
 */
#include "lib/time/calendar.h"

#include <stdbool.h>
#include <stddef.h>

bool calendar_leap_year(int year)
{
    return (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
}

int calendar_days_in_month(int year, int month)
{
    static const int days[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    return month == 2 && calendar_leap_year(year) ? 29 : days[month - 1];
}

int calendar_weekday(int year, int month, int day)
{
    /* Sakamoto's method. */
    static const int offset[12] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
    if (month < 3) {
        year--;
    }
    const int w = (year + year / 4 - year / 100 + year / 400 + offset[month - 1] + day) % 7;
    return w < 0 ? w + 7 : w;
}

const char *calendar_month_name(int month)
{
    static const char *const names[12] = {"January",   "February", "March",    "April",
                                          "May",       "June",     "July",     "August",
                                          "September", "October",  "November", "December"};
    return month >= 1 && month <= 12 ? names[month - 1] : "?";
}

static void put_number(char *at, int value)
{
    at[0] = value >= 10 ? (char)('0' + value / 10) : ' ';
    at[1] = (char)('0' + value % 10);
}

int calendar_lines(int year, int month, int highlight,
                   char lines[CALENDAR_LINES][CALENDAR_LINE + 2])
{
    for (int l = 0; l < CALENDAR_LINES; l++) {
        for (int c = 0; c < CALENDAR_LINE + 1; c++) {
            lines[l][c] = ' ';
        }
        lines[l][CALENDAR_LINE + 1] = '\0';
    }
    /* "   December 2026", centered. */
    char title[32];
    size_t n = 0;
    for (const char *c = calendar_month_name(month); *c != '\0'; c++) {
        title[n++] = *c;
    }
    title[n++] = ' ';
    char digits[12];
    size_t d = 0;
    for (int y = year; y > 0 && d < sizeof digits; y /= 10) {
        digits[d++] = (char)('0' + y % 10);
    }
    while (d > 0) {
        title[n++] = digits[--d];
    }
    const size_t start = n < CALENDAR_LINE ? (CALENDAR_LINE - n) / 2 : 0;
    for (size_t i = 0; i < n && start + i < CALENDAR_LINE; i++) {
        lines[0][start + i] = title[i];
    }
    static const char weekdays[] = "Su Mo Tu We Th Fr Sa";
    for (size_t i = 0; weekdays[i] != '\0'; i++) {
        lines[1][i] = weekdays[i];
    }
    int line = 2, column = calendar_weekday(year, month, 1);
    const int days = calendar_days_in_month(year, month);
    for (int day = 1; day <= days; day++) {
        char *at = &lines[line][column * 3];
        put_number(at, day);
        if (day == highlight && (at[0] == ' ' || column > 0)) {
            /* "[5]" over " 5 ", "[15]" over the space before "15" too. */
            at[at[0] == ' ' ? 0 : -1] = '[';
            at[2] = ']';
        }
        if (++column == 7 && day < days) {
            column = 0;
            line++;
        }
    }
    for (int l = 0; l <= line; l++) {
        lines[l][CALENDAR_LINE] = '\0';
    }
    return line + 1;
}
