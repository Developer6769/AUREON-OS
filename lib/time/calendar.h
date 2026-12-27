/*
 * lib/time/calendar.h - Dates in the Gregorian calendar, for the cal command.
 *
 * Pure computation, also compiled into the host-side unit tests
 * (tests/unit/test_calendar.c).
 */
#ifndef AUREON_LIB_CALENDAR_H
#define AUREON_LIB_CALENDAR_H

#include <stdbool.h>

bool calendar_leap_year(int year);

/* Days in `month` (1-12) of `year`. */
int calendar_days_in_month(int year, int month);

/* The day of the week, 0 for Sunday to 6 for Saturday. */
int calendar_weekday(int year, int month, int day);

/* "January", ... for 1-12. */
const char *calendar_month_name(int month);

#define CALENDAR_LINE  21 /* characters in a line of calendar_lines(), "Su Mo ... Sa " */
#define CALENDAR_LINES 8  /* title, weekdays, and up to 6 weeks */

/*
 * The month as cal prints it, each line CALENDAR_LINE characters wide
 * (padded with spaces) and NUL-terminated; `highlight` (or 0) is a day
 * marked with brackets in place of the spaces around it. Returns the
 * number of lines.
 */
int calendar_lines(int year, int month, int highlight,
                   char lines[CALENDAR_LINES][CALENDAR_LINE + 2]);
/* (A two-digit day at the start of a week is not marked: no room.) */

#endif /* AUREON_LIB_CALENDAR_H */
