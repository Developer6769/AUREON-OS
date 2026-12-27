/*
 * lib/time/timezone.h - Turning the clock's UTC time into local time.
 *
 * A zone is an offset from UTC, maybe with the European Union's summer
 * time (one hour more from 01:00 UTC on the last Sunday of March to 01:00
 * UTC on the last Sunday of October). The default is Europe/Sofia.
 */
#ifndef AUREON_LIB_TIMEZONE_H
#define AUREON_LIB_TIMEZONE_H

#include "drivers/rtc/rtc_decode.h"

#include <stdbool.h>

struct time_zone {
    int offset_minutes; /* east of UTC, without summer time */
    bool eu_summer_time;
    char standard[12], summer[12]; /* abbreviations: "EET", "EEST" */
    char name[24];                 /* as typed back by timezone_parse: "sofia" */
};

/* Europe/Sofia: EET (UTC+2), EEST (UTC+3) in summer. */
struct time_zone timezone_default(void);

/*
 * Read a zone: a city or name ("sofia", "bulgaria", "eet", "london", "uk",
 * "berlin", "paris", "cet", "utc", "gmt") or a fixed offset ("+2", "-5",
 * "+5:30", "utc+3"). False if it is none of these.
 */
bool timezone_parse(const char *text, struct time_zone *zone);

/* Whether EU summer time is in effect at UTC time `utc`. */
bool timezone_eu_summer(const struct rtc_date *utc);

/* `utc` moved by `minutes` (either way), across days, months and years. */
void timezone_add_minutes(struct rtc_date *date, int minutes);

/* The local time at UTC time `utc`; its abbreviation in *abbreviation. */
void timezone_local(const struct time_zone *zone, const struct rtc_date *utc,
                    struct rtc_date *local, const char **abbreviation);

/* The names timezone_parse() knows, for help text. */
extern const char *const timezone_names[];

#endif /* AUREON_LIB_TIMEZONE_H */
