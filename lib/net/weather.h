/*
 * lib/net/weather.h - The weather, from wttr.in's one-line text format.
 * Pure computation, also compiled into the host-side unit tests
 * (tests/unit/test_weather.c).
 */
#ifndef AUREON_LIB_WEATHER_H
#define AUREON_LIB_WEATHER_H

#include <stdbool.h>
#include <stddef.h>

/* The request's path: place, conditions, temperature and humidity, '|'
 * between them, in metric units. With no place in it, wttr.in finds one
 * from the address the request comes from. */
#define WEATHER_PATH "/?format=%l%7C%C%7C%t%7C%h&m"

#define WEATHER_FIELD_MAX 40

struct weather {
    char place[WEATHER_FIELD_MAX];
    char conditions[WEATHER_FIELD_MAX];
    char temperature[WEATHER_FIELD_MAX]; /* "+1C": the degree sign is not ASCII */
    char humidity[WEATHER_FIELD_MAX];
};

/* Read a response body such as "Sofia, BG|Light rain|+5°C|81%". Bytes
 * outside printable ASCII are left out and fields cut to fit. False unless
 * there are exactly four fields, none of them empty. */
bool weather_parse(const char *body, size_t size, struct weather *out);

#endif /* AUREON_LIB_WEATHER_H */
