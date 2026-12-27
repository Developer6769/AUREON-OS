/*
 * tests/unit/test_calendar.c - Host tests for lib/time/calendar.c.
 */
#include "lib/time/calendar.h"

#include "unit_test.h"

#include <string.h>

/* A line with its trailing spaces cut off. */
static const char *trimmed(const char *line)
{
    static char out[32];
    size_t n = strlen(line);
    memcpy(out, line, n + 1);
    while (n > 0 && out[n - 1] == ' ') {
        out[--n] = '\0';
    }
    return out;
}

int main(void)
{
    CHECK_EQ(calendar_leap_year(2024), true);
    CHECK_EQ(calendar_leap_year(2026), false);
    CHECK_EQ(calendar_leap_year(1900), false);
    CHECK_EQ(calendar_leap_year(2000), true);
    CHECK_EQ(calendar_days_in_month(2024, 2), 29);
    CHECK_EQ(calendar_days_in_month(2026, 2), 28);
    CHECK_EQ(calendar_days_in_month(2026, 4), 30);
    CHECK_EQ(calendar_days_in_month(2026, 12), 31);
    CHECK_EQ(calendar_weekday(1970, 1, 1), 4);   /* Thursday */
    CHECK_EQ(calendar_weekday(2000, 1, 1), 6);   /* Saturday */
    CHECK_EQ(calendar_weekday(2026, 12, 16), 3); /* Wednesday */
    CHECK_EQ(calendar_weekday(2024, 2, 29), 4);  /* Thursday */
    CHECK_EQ(calendar_weekday(1600, 3, 1), 3);   /* Wednesday */
    CHECK_EQ(strcmp(calendar_month_name(9), "September"), 0);

    char lines[CALENDAR_LINES][CALENDAR_LINE + 2];
    int n = calendar_lines(2026, 12, 16, lines);
    CHECK_EQ(n, 7);
    CHECK_EQ(strcmp(trimmed(lines[0]), "    December 2026"), 0);
    CHECK_EQ(strcmp(trimmed(lines[1]), "Su Mo Tu We Th Fr Sa"), 0);
    CHECK_EQ(strcmp(trimmed(lines[2]), "       1  2  3  4  5"), 0);
    CHECK_EQ(strcmp(trimmed(lines[4]), "13 14 15[16]17 18 19"), 0);
    CHECK_EQ(strcmp(trimmed(lines[6]), "27 28 29 30 31"), 0);
    CHECK_EQ(strlen(lines[2]), CALENDAR_LINE);

    /* February 2026 starts on a Sunday and fills exactly four weeks. */
    n = calendar_lines(2026, 2, 0, lines);
    CHECK_EQ(n, 6);
    CHECK_EQ(strcmp(trimmed(lines[2]), " 1  2  3  4  5  6  7"), 0);
    CHECK_EQ(strcmp(trimmed(lines[5]), "22 23 24 25 26 27 28"), 0);

    /* A one-digit day, and one at the end of a week. */
    calendar_lines(2026, 2, 3, lines);
    CHECK_EQ(strcmp(trimmed(lines[2]), " 1  2 [3] 4  5  6  7"), 0);
    calendar_lines(2026, 2, 14, lines);
    CHECK_EQ(strcmp(trimmed(lines[3]), " 8  9 10 11 12 13[14]"), 0);
    calendar_lines(2026, 2, 1, lines);
    CHECK_EQ(strcmp(trimmed(lines[2]), "[1] 2  3  4  5  6  7"), 0);

    /* August 2026: starts on a Saturday, so six weeks. */
    CHECK_EQ(calendar_lines(2026, 8, 0, lines), 8);
    CHECK_EQ(strcmp(trimmed(lines[2]), "                   1"), 0);
    CHECK_EQ(strcmp(trimmed(lines[7]), "30 31"), 0);
    UNIT_TEST_MAIN_END("calendar");
}
