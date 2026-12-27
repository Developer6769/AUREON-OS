/*
 * tests/unit/test_weather.c - Host tests for lib/net/weather.c.
 */
#include "lib/net/weather.h"

#include "unit_test.h"

#include <string.h>

static bool parse(const char *text, struct weather *w)
{
    return weather_parse(text, strlen(text), w);
}

int main(void)
{
    struct weather w;
    /* As wttr.in sends it: UTF-8 degree sign, a trailing newline. */
    CHECK_EQ(parse("Sofia, BG|Light rain|+5\xc2\xb0"
                   "C|81%\n",
                   &w),
             true);
    CHECK_EQ(strcmp(w.place, "Sofia, BG"), 0);
    CHECK_EQ(strcmp(w.conditions, "Light rain"), 0);
    CHECK_EQ(strcmp(w.temperature, "+5C"), 0);
    CHECK_EQ(strcmp(w.humidity, "81%"), 0);

    /* Too few or too many fields, or an empty one. */
    CHECK_EQ(parse("Unknown location; please try ~42.7,23.3", &w), false);
    CHECK_EQ(parse("a|b|c", &w), false);
    CHECK_EQ(parse("a|b|c|d|e", &w), false);
    CHECK_EQ(parse("a||c|d", &w), false);
    CHECK_EQ(parse("a|b|c|", &w), false);
    CHECK_EQ(parse("", &w), false);

    /* A long field is cut, and still ends in a NUL. */
    char long_body[200];
    memset(long_body, 'x', 100);
    memcpy(long_body + 100, "|b|c|d", 7);
    CHECK_EQ(parse(long_body, &w), true);
    CHECK_EQ(strlen(w.place), (size_t)WEATHER_FIELD_MAX - 1);

    /* NUL bytes in the body are dropped, not taken as the end. */
    CHECK_EQ(weather_parse("a|b\0b|c|d", 9, &w), true);
    CHECK_EQ(strcmp(w.conditions, "bb"), 0);
    UNIT_TEST_MAIN_END("weather");
}
