/*
 * drivers/rtc/rtc_decode.c - Turning CMOS clock registers into a date.
 * See rtc_decode.h.
 */
#include "drivers/rtc/rtc_decode.h"

#include <stdbool.h>
#include <stdint.h>

/* A BCD byte as a number, or 0xff if a digit is not 0-9. */
static unsigned int from_bcd(uint8_t value)
{
    const unsigned int high = value >> 4;
    const unsigned int low = value & 0x0f;
    if (high > 9 || low > 9) {
        return 0xff;
    }
    return high * 10 + low;
}

static unsigned int field(uint8_t value, bool binary)
{
    return binary ? value : from_bcd(value);
}

static unsigned int days_in_month(unsigned int year, unsigned int month)
{
    static const unsigned char days[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (month == 2 && year % 4 == 0) {
        return 29; /* 2000-2099: every fourth year is a leap year */
    }
    return days[month - 1];
}

int rtc_decode(const struct rtc_registers *registers, struct rtc_date *date)
{
    const bool binary = (registers->status_b & RTC_B_BINARY) != 0;
    const bool pm =
        (registers->status_b & RTC_B_24_HOUR) == 0 && (registers->hour & RTC_HOUR_PM) != 0;
    const uint8_t hour_value = (registers->status_b & RTC_B_24_HOUR) != 0
                                   ? registers->hour
                                   : (uint8_t)(registers->hour & ~RTC_HOUR_PM);
    unsigned int hour = field(hour_value, binary);
    if ((registers->status_b & RTC_B_24_HOUR) == 0) {
        if (hour < 1 || hour > 12) {
            return -1;
        }
        hour = hour % 12 + (pm ? 12 : 0); /* 12 AM is 0, 12 PM is 12 */
    }
    const unsigned int year = field(registers->year, binary);
    const unsigned int month = field(registers->month, binary);
    const unsigned int day = field(registers->day, binary);
    const unsigned int minute = field(registers->minute, binary);
    const unsigned int second = field(registers->second, binary);
    if (year > 99 || month < 1 || month > 12 || hour > 23 || minute > 59 || second > 59) {
        return -1;
    }
    if (day < 1 || day > days_in_month(2000 + year, month)) {
        return -1;
    }
    *date = (struct rtc_date){2000 + year, month, day, hour, minute, second};
    return 0;
}

uint32_t rtc_unix_time(const struct rtc_date *date)
{
    const unsigned int years = date->year - 2000;
    unsigned int days = 10957 + years * 365 + (years + 3) / 4; /* to 2000, then to this year */
    for (unsigned int month = 1; month < date->month; month++) {
        days += days_in_month(date->year, month);
    }
    days += date->day - 1;
    return ((days * 24 + date->hour) * 60 + date->minute) * 60 + date->second;
}

static void two_digits(char *out, unsigned int value)
{
    out[0] = (char)('0' + value / 10 % 10);
    out[1] = (char)('0' + value % 10);
}

void rtc_format(const struct rtc_date *date, char out[RTC_DATE_TEXT_SIZE])
{
    two_digits(out, date->year / 100);
    two_digits(out + 2, date->year % 100);
    out[4] = '-';
    two_digits(out + 5, date->month);
    out[7] = '-';
    two_digits(out + 8, date->day);
    out[10] = ' ';
    two_digits(out + 11, date->hour);
    out[13] = ':';
    two_digits(out + 14, date->minute);
    out[16] = ':';
    two_digits(out + 17, date->second);
    out[19] = '\0';
}
