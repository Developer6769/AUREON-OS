/*
 * tests/unit/test_rtc.c - Host tests for drivers/rtc/rtc_decode.c.
 */
#include "drivers/rtc/rtc_decode.h"
#include "unit_test.h"

#include <string.h>

static void check_date(struct rtc_registers r, const char *expected)
{
    struct rtc_date date;
    CHECK_EQ(rtc_decode(&r, &date), 0);
    char text[RTC_DATE_TEXT_SIZE];
    rtc_format(&date, text);
    if (strcmp(text, expected) != 0) {
        fprintf(stderr, "    decoded \"%s\", expected \"%s\"\n", text, expected);
    }
    CHECK_EQ(strcmp(text, expected), 0);
}

static void check_invalid(struct rtc_registers r)
{
    struct rtc_date date;
    CHECK_EQ(rtc_decode(&r, &date), -1);
}

static void test_formats(void)
{
    /* BCD, 24-hour: QEMU's default. */
    check_date((struct rtc_registers){0x45, 0x30, 0x21, 0x15, 0x12, 0x26, RTC_B_24_HOUR},
               "2026-12-15 21:30:45");
    /* Binary, 24-hour. */
    check_date((struct rtc_registers){45, 30, 21, 15, 12, 26, RTC_B_24_HOUR | RTC_B_BINARY},
               "2026-12-15 21:30:45");
    /* 12-hour, BCD: 12 AM is midnight, 12 PM noon, 9 PM is 21. */
    check_date((struct rtc_registers){0, 0, 0x12, 1, 1, 0, 0}, "2000-01-01 00:00:00");
    check_date((struct rtc_registers){0, 0, 0x12 | RTC_HOUR_PM, 1, 1, 0, 0}, "2000-01-01 12:00:00");
    check_date((struct rtc_registers){0, 0, 0x09 | RTC_HOUR_PM, 1, 1, 0, 0}, "2000-01-01 21:00:00");
    check_date((struct rtc_registers){0x59, 0x59, 0x11 | RTC_HOUR_PM, 0x31, 0x12, 0x99, 0},
               "2099-12-31 23:59:59");
    /* 12-hour, binary. */
    check_date((struct rtc_registers){1, 2, 3 | RTC_HOUR_PM, 4, 5, 6, RTC_B_BINARY},
               "2006-05-04 15:02:01");
    /* Leap days. */
    check_date((struct rtc_registers){0, 0, 0, 0x29, 0x02, 0x24, RTC_B_24_HOUR},
               "2024-02-29 00:00:00");
}

static void test_invalid(void)
{
    check_invalid((struct rtc_registers){0x60, 0, 0, 1, 1, 0, RTC_B_24_HOUR});    /* second */
    check_invalid((struct rtc_registers){0, 0x60, 0, 1, 1, 0, RTC_B_24_HOUR});    /* minute */
    check_invalid((struct rtc_registers){0, 0, 0x24, 1, 1, 0, RTC_B_24_HOUR});    /* hour */
    check_invalid((struct rtc_registers){0, 0, 0x13, 1, 1, 0, 0});                /* 12-hour */
    check_invalid((struct rtc_registers){0, 0, 0x00, 1, 1, 0, 0});                /* 12-hour */
    check_invalid((struct rtc_registers){0, 0, 0, 0, 1, 0, RTC_B_24_HOUR});       /* day 0 */
    check_invalid((struct rtc_registers){0, 0, 0, 0x32, 1, 0, RTC_B_24_HOUR});    /* day 32 */
    check_invalid((struct rtc_registers){0, 0, 0, 0x29, 2, 0x25, RTC_B_24_HOUR}); /* not leap */
    check_invalid((struct rtc_registers){0, 0, 0, 0x31, 4, 0, RTC_B_24_HOUR});    /* April 31 */
    check_invalid((struct rtc_registers){0, 0, 0, 1, 0x13, 0, RTC_B_24_HOUR});    /* month */
    check_invalid((struct rtc_registers){0, 0, 0, 1, 0, 0, RTC_B_24_HOUR});       /* month 0 */
    check_invalid((struct rtc_registers){0x0a, 0, 0, 1, 1, 0, RTC_B_24_HOUR});    /* not BCD */
    check_invalid((struct rtc_registers){0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff});
    check_invalid((struct rtc_registers){0, 0, 0, 1, 1, 100, RTC_B_24_HOUR | RTC_B_BINARY});
}

static void test_every_valid_bcd_time(void)
{
    /* Every hour, minute and second in 24-hour BCD round-trips. */
    for (unsigned int h = 0; h < 24; h++) {
        for (unsigned int m = 0; m < 60; m++) {
            for (unsigned int s = 0; s < 60; s++) {
                const struct rtc_registers r = {(uint8_t)((s / 10) << 4 | s % 10),
                                                (uint8_t)((m / 10) << 4 | m % 10),
                                                (uint8_t)((h / 10) << 4 | h % 10),
                                                1,
                                                1,
                                                0,
                                                RTC_B_24_HOUR};
                struct rtc_date date;
                CHECK_EQ(rtc_decode(&r, &date), 0);
                CHECK_EQ(date.hour * 3600 + date.minute * 60 + date.second, h * 3600 + m * 60 + s);
            }
        }
    }
}

static void test_unix_time(void)
{
    /* As date -u +%s says. */
    CHECK_EQ(rtc_unix_time(&(struct rtc_date){2000, 1, 1, 0, 0, 0}), 946684800);
    CHECK_EQ(rtc_unix_time(&(struct rtc_date){2000, 3, 1, 0, 0, 0}), 951868800);
    CHECK_EQ(rtc_unix_time(&(struct rtc_date){2026, 12, 24, 21, 57, 3}), 1798149423);
    CHECK_EQ(rtc_unix_time(&(struct rtc_date){2099, 12, 31, 23, 59, 59}), 4102444799);
}

int main(void)
{
    test_unix_time();
    test_formats();
    test_invalid();
    test_every_valid_bcd_time();
    UNIT_TEST_MAIN_END("rtc");
}
