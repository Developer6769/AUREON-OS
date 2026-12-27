/*
 * lib/net/weather.c - The weather, from wttr.in's one-line text format. See
 * weather.h.
 */
#include "lib/net/weather.h"

bool weather_parse(const char *body, size_t size, struct weather *out)
{
    char *fields[4] = {out->place, out->conditions, out->temperature, out->humidity};
    size_t field = 0, length = 0;
    out->place[0] = out->conditions[0] = out->temperature[0] = out->humidity[0] = '\0';
    for (size_t i = 0; i < size; i++) {
        const char c = body[i];
        if (c == '|') {
            if (length == 0 || ++field == 4) {
                return false;
            }
            length = 0;
        } else if (c >= ' ' && c <= '~' && length + 1 < WEATHER_FIELD_MAX) {
            fields[field][length++] = c;
            fields[field][length] = '\0';
        }
    }
    return field == 3 && length > 0;
}
