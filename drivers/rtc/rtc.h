/*
 * drivers/rtc/rtc.h - Reading the date and time from the CMOS clock.
 *
 * QEMU starts the clock at the host's time in UTC; a real PC keeps whatever
 * it was set to, usually local time.
 */
#ifndef AUREON_DRIVERS_RTC_RTC_H
#define AUREON_DRIVERS_RTC_RTC_H

#include "drivers/rtc/rtc_decode.h"

/* Read the clock. Returns 0, or -1 if it holds no valid date. */
int rtc_read(struct rtc_date *date);

#endif /* AUREON_DRIVERS_RTC_RTC_H */
