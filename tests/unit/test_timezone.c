/*
 * tests/unit/test_timezone.c - Host tests for lib/time/timezone.c.
 */
#include "lib/time/timezone.h"

#include "unit_test.h"

#include <string.h>

static struct rtc_date at(unsigned int year, unsigned int month, unsigned int day,
                          unsigned int hour, unsigned int minute)
{
    return (struct rtc_date){year, month, day, hour, minute, 0};
}

static bool is(const struct rtc_date *d, unsigned int year, unsigned int month, unsigned int day,
               unsigned int hour, unsigned int minute)
{
    return d->year == year && d->month == month && d->day == day && d->hour == hour &&
           d->minute == minute;
}

int main(void)
{
    const struct time_zone sofia = timezone_default();
    struct rtc_date local;
    const char *abbreviation;

    /* Winter: UTC+2. 17:59 UTC is 19:59 in Sofia. */
    struct rtc_date utc = at(2026, 12, 16, 17, 59);
    timezone_local(&sofia, &utc, &local, &abbreviation);
    CHECK_EQ(is(&local, 2026, 12, 16, 19, 59), true);
    CHECK_EQ(strcmp(abbreviation, "EET"), 0);

    /* Summer: UTC+3. */
    utc = at(2026, 7, 1, 12, 0);
    timezone_local(&sofia, &utc, &local, &abbreviation);
    CHECK_EQ(is(&local, 2026, 7, 1, 15, 0), true);
    CHECK_EQ(strcmp(abbreviation, "EEST"), 0);

    /* 2026's changes: Sunday 29 March and Sunday 25 October, 01:00 UTC. */
    utc = at(2026, 3, 29, 0, 59);
    CHECK_EQ(timezone_eu_summer(&utc), false);
    utc = at(2026, 3, 29, 1, 0);
    CHECK_EQ(timezone_eu_summer(&utc), true);
    utc = at(2026, 10, 25, 0, 59);
    CHECK_EQ(timezone_eu_summer(&utc), true);
    utc = at(2026, 10, 25, 1, 0);
    CHECK_EQ(timezone_eu_summer(&utc), false);
    utc = at(2025, 3, 30, 1, 0); /* 2025: 30 March */
    CHECK_EQ(timezone_eu_summer(&utc), true);
    utc = at(2025, 3, 29, 23, 0);
    CHECK_EQ(timezone_eu_summer(&utc), false);

    /* Across midnight, a month and a year, both ways. */
    utc = at(2026, 12, 31, 23, 30);
    timezone_local(&sofia, &utc, &local, &abbreviation);
    CHECK_EQ(is(&local, 2027, 1, 1, 1, 30), true);
    struct rtc_date d = at(2024, 3, 1, 0, 10);
    timezone_add_minutes(&d, -20);
    CHECK_EQ(is(&d, 2024, 2, 29, 23, 50), true);
    d = at(2027, 1, 1, 2, 0);
    timezone_add_minutes(&d, -5 * 60);
    CHECK_EQ(is(&d, 2026, 12, 31, 21, 0), true);
    d = at(2026, 4, 30, 22, 0);
    timezone_add_minutes(&d, 3 * 60);
    CHECK_EQ(is(&d, 2026, 5, 1, 1, 0), true);

    /* Names and offsets. */
    struct time_zone zone;
    CHECK_EQ(timezone_parse("Bulgaria", &zone), true);
    CHECK_EQ(zone.offset_minutes, 120);
    CHECK_EQ(timezone_parse("london", &zone), true);
    utc = at(2026, 7, 1, 12, 0);
    timezone_local(&zone, &utc, &local, &abbreviation);
    CHECK_EQ(is(&local, 2026, 7, 1, 13, 0), true);
    CHECK_EQ(strcmp(abbreviation, "BST"), 0);
    CHECK_EQ(timezone_parse("UTC", &zone), true);
    timezone_local(&zone, &utc, &local, &abbreviation);
    CHECK_EQ(is(&local, 2026, 7, 1, 12, 0), true);
    CHECK_EQ(timezone_parse("+5:30", &zone), true);
    CHECK_EQ(zone.offset_minutes, 330);
    CHECK_EQ(strcmp(zone.standard, "UTC+5:30"), 0);
    CHECK_EQ(timezone_parse("utc-5", &zone), true);
    CHECK_EQ(zone.offset_minutes, -300);
    CHECK_EQ(strcmp(zone.name, "-5"), 0);
    CHECK_EQ(timezone_parse("+15", &zone), false);
    CHECK_EQ(timezone_parse("+5:60", &zone), false);
    CHECK_EQ(timezone_parse("mars", &zone), false);
    CHECK_EQ(timezone_parse("+", &zone), false);
    CHECK_EQ(timezone_parse("2", &zone), false);
    UNIT_TEST_MAIN_END("timezone");
}
