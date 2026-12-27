/*
 * lib/time/timezone.c - Turning the clock's UTC time into local time.
 */
#include "lib/time/timezone.h"

#include "lib/time/calendar.h"

#include <stdbool.h>
#include <stddef.h>

static void copy(char *to, const char *from, size_t size)
{
    size_t i = 0;
    for (; from[i] != '\0' && i + 1 < size; i++) {
        to[i] = from[i];
    }
    to[i] = '\0';
}

static char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
}

static bool same(const char *a, const char *b)
{
    for (; *a != '\0' && lower(*a) == *b; a++, b++) {
    }
    return *a == '\0' && *b == '\0';
}

static struct time_zone make(int offset, bool summer, const char *standard, const char *summer_name,
                             const char *name)
{
    struct time_zone zone = {.offset_minutes = offset, .eu_summer_time = summer};
    copy(zone.standard, standard, sizeof zone.standard);
    copy(zone.summer, summer_name, sizeof zone.summer);
    copy(zone.name, name, sizeof zone.name);
    return zone;
}

struct time_zone timezone_default(void)
{
    return make(120, true, "EET", "EEST", "sofia");
}

const char *const timezone_names[] = {"sofia", "bulgaria", "eet", "london", "uk", "berlin",
                                      "paris", "cet",      "utc", "gmt",    NULL};

static const struct {
    const char *name;
    int offset;
    bool summer;
    const char *standard, *summer_name;
} known[] = {
    {"sofia", 120, true, "EET", "EEST"}, {"bulgaria", 120, true, "EET", "EEST"},
    {"eet", 120, true, "EET", "EEST"},   {"london", 0, true, "GMT", "BST"},
    {"uk", 0, true, "GMT", "BST"},       {"berlin", 60, true, "CET", "CEST"},
    {"paris", 60, true, "CET", "CEST"},  {"cet", 60, true, "CET", "CEST"},
    {"utc", 0, false, "UTC", "UTC"},     {"gmt", 0, false, "GMT", "GMT"},
};

/* "+2", "-5", "+5:30" (hours up to 14). */
static bool parse_offset(const char *text, int *minutes)
{
    const int sign = *text == '-' ? -1 : 1;
    if (*text != '+' && *text != '-') {
        return false;
    }
    text++;
    int hours = 0, extra = 0, digits = 0;
    for (; *text >= '0' && *text <= '9'; text++, digits++) {
        hours = hours * 10 + (*text - '0');
    }
    if (digits == 0 || digits > 2 || hours > 14) {
        return false;
    }
    if (*text == ':') {
        text++;
        if (text[0] < '0' || text[0] > '5' || text[1] < '0' || text[1] > '9' || text[2] != '\0') {
            return false;
        }
        extra = (text[0] - '0') * 10 + (text[1] - '0');
    } else if (*text != '\0') {
        return false;
    }
    *minutes = sign * (hours * 60 + extra);
    return true;
}

bool timezone_parse(const char *text, struct time_zone *zone)
{
    for (size_t i = 0; i < sizeof known / sizeof known[0]; i++) {
        if (same(text, known[i].name)) {
            *zone = make(known[i].offset, known[i].summer, known[i].standard, known[i].summer_name,
                         known[i].name);
            return true;
        }
    }
    const char *offset_text = text;
    if (lower(text[0]) == 'u' && lower(text[1]) == 't' && lower(text[2]) == 'c' &&
        (text[3] == '+' || text[3] == '-')) {
        offset_text = text + 3;
    }
    int minutes;
    if (!parse_offset(offset_text, &minutes)) {
        return false;
    }
    char abbreviation[16] = "UTC";
    size_t n = 3;
    for (const char *c = offset_text; *c != '\0' && n + 1 < sizeof abbreviation; c++) {
        abbreviation[n++] = *c;
    }
    abbreviation[n] = '\0';
    char name[24];
    copy(name, offset_text, sizeof name);
    *zone = make(minutes, false, abbreviation, abbreviation, name);
    return true;
}

/* The day of the month of `month`'s last Sunday. */
static unsigned int last_sunday(unsigned int year, unsigned int month)
{
    const int last = calendar_days_in_month((int)year, (int)month);
    return (unsigned int)(last - calendar_weekday((int)year, (int)month, last));
}

bool timezone_eu_summer(const struct rtc_date *utc)
{
    if (utc->month < 3 || utc->month > 10) {
        return false;
    }
    if (utc->month > 3 && utc->month < 10) {
        return true;
    }
    const unsigned int change = last_sunday(utc->year, utc->month);
    const bool after = utc->day > change || (utc->day == change && utc->hour >= 1);
    return utc->month == 3 ? after : !after;
}

void timezone_add_minutes(struct rtc_date *date, int minutes)
{
    int total = (int)(date->hour * 60 + date->minute) + minutes;
    int days = 0;
    while (total < 0) {
        total += 24 * 60;
        days--;
    }
    while (total >= 24 * 60) {
        total -= 24 * 60;
        days++;
    }
    date->hour = (unsigned int)(total / 60);
    date->minute = (unsigned int)(total % 60);
    for (; days > 0; days--) {
        if ((int)date->day < calendar_days_in_month((int)date->year, (int)date->month)) {
            date->day++;
        } else if (date->month < 12) {
            date->day = 1;
            date->month++;
        } else {
            date->day = 1;
            date->month = 1;
            date->year++;
        }
    }
    for (; days < 0; days++) {
        if (date->day > 1) {
            date->day--;
        } else if (date->month > 1) {
            date->month--;
            date->day = (unsigned int)calendar_days_in_month((int)date->year, (int)date->month);
        } else {
            date->year--;
            date->month = 12;
            date->day = 31;
        }
    }
}

void timezone_local(const struct time_zone *zone, const struct rtc_date *utc,
                    struct rtc_date *local, const char **abbreviation)
{
    const bool summer = zone->eu_summer_time && timezone_eu_summer(utc);
    *local = *utc;
    timezone_add_minutes(local, zone->offset_minutes + (summer ? 60 : 0));
    *abbreviation = summer ? zone->summer : zone->standard;
}
