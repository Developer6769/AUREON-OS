/*
 * drivers/rtc/rtc_decode.h - Turning CMOS clock registers into a date.
 *
 * The PC's real-time clock keeps the date in CMOS registers, in BCD or in
 * binary, with the hour in 24- or 12-hour form, as status register B says.
 * Pure computation, also compiled into the host-side unit tests
 * (tests/unit/test_rtc.c).
 */
#ifndef AUREON_DRIVERS_RTC_RTC_DECODE_H
#define AUREON_DRIVERS_RTC_RTC_DECODE_H

#include <stddef.h>
#include <stdint.h>

/* Status register B. */
#define RTC_B_24_HOUR 0x02 /* hours 0-23; otherwise 1-12 with RTC_HOUR_PM */
#define RTC_B_BINARY  0x04 /* binary values; otherwise BCD */
#define RTC_HOUR_PM   0x80 /* in 12-hour form */

/* The registers as read. */
struct rtc_registers {
    uint8_t second, minute, hour, day, month, year; /* year: 0-99 */
    uint8_t status_b;
};

struct rtc_date {
    unsigned int year; /* 2000-2099: the clock keeps two digits */
    unsigned int month, day, hour, minute, second;
};

/* Decode the registers. Returns 0, or -1 if a field is out of range (as
 * from a clock that was never set). */
int rtc_decode(const struct rtc_registers *registers, struct rtc_date *date);

/* Seconds since 1970 (UTC). */
uint32_t rtc_unix_time(const struct rtc_date *date);

/* Bytes rtc_format() needs: "2026-12-15 09:30:00" and the NUL. */
#define RTC_DATE_TEXT_SIZE 20

/* Write `date` as "YYYY-MM-DD hh:mm:ss". */
void rtc_format(const struct rtc_date *date, char out[RTC_DATE_TEXT_SIZE]);

#endif /* AUREON_DRIVERS_RTC_RTC_DECODE_H */
