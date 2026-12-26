/*
 * drivers/rtc/rtc.c - Reading the date and time from the CMOS clock.
 * See rtc.h.
 *
 * Registers are read through ports 0x70 (index) and 0x71 (data). The clock
 * updates its registers once a second; register A's top bit is set while it
 * does, and a read then can mix two seconds. So the read waits for the
 * update to end, and repeats until two reads in a row agree.
 */
#include "drivers/rtc/rtc.h"

#include "arch/x86_64/io.h"
#include "arch/x86_64/spinlock.h"
#include "drivers/rtc/rtc_decode.h"

#include <stdint.h>

#define CMOS_INDEX       0x70
#define CMOS_DATA        0x71
#define CMOS_NMI_DISABLE 0x80 /* index bit 7: keep NMIs off during the access */

#define REG_SECOND        0x00
#define REG_MINUTE        0x02
#define REG_HOUR          0x04
#define REG_DAY           0x07
#define REG_MONTH         0x08
#define REG_YEAR          0x09
#define REG_STATUS_A      0x0a
#define REG_STATUS_B      0x0b
#define STATUS_A_UPDATING 0x80

/* An index is good for the next data access, whichever CPU makes it. */
static struct spinlock cmos_lock = SPINLOCK_INIT("rtc: lock taken twice on one CPU");

static uint8_t cmos_read(uint8_t reg)
{
    const bool enabled = spin_lock_irqsave(&cmos_lock);
    outb(CMOS_INDEX, CMOS_NMI_DISABLE | reg);
    const uint8_t value = inb(CMOS_DATA);
    spin_unlock_irqrestore(&cmos_lock, enabled);
    return value;
}

static void read_registers(struct rtc_registers *r)
{
    /* Bounded: the update takes under 2 ms, and a stuck flag must not hang. */
    for (unsigned int i = 0; i < 1000000 && (cmos_read(REG_STATUS_A) & STATUS_A_UPDATING); i++) {
    }
    r->second = cmos_read(REG_SECOND);
    r->minute = cmos_read(REG_MINUTE);
    r->hour = cmos_read(REG_HOUR);
    r->day = cmos_read(REG_DAY);
    r->month = cmos_read(REG_MONTH);
    r->year = cmos_read(REG_YEAR);
    r->status_b = cmos_read(REG_STATUS_B);
}

static int same(const struct rtc_registers *a, const struct rtc_registers *b)
{
    return a->second == b->second && a->minute == b->minute && a->hour == b->hour &&
           a->day == b->day && a->month == b->month && a->year == b->year;
}

int rtc_read(struct rtc_date *date)
{
    struct rtc_registers previous, current;
    read_registers(&current);
    for (int attempt = 0; attempt < 5; attempt++) {
        previous = current;
        read_registers(&current);
        if (same(&previous, &current)) {
            break;
        }
    }
    return rtc_decode(&current, date);
}
