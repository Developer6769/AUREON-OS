/*
 * lib/art/aurora.c - The desktops' wallpaper. See aurora.h.
 */
#include "lib/art/aurora.h"

const struct aurora_theme aurora_themes[AURORA_THEMES] = {
    {"Aurora", 0x080b20, 0x2a1748, 0x34e6a0, 0x9cffd0, 0xb45cff, 0x0b0e1e, 0x34e6a0, 0x7ff0c0},
    {"Sunset", 0x1b1038, 0xc4553f, 0xff9a4a, 0xffe0a0, 0xff4f7a, 0x1a0c1e, 0xff9a4a, 0xffc890},
    {"Ocean", 0x04121f, 0x0a4a66, 0x2fc4e8, 0xb0f4ff, 0x2f6fd8, 0x03101a, 0x2fc4e8, 0x8ce8ff},
    {"Rose", 0x160a1c, 0x4a1a3c, 0xff6fb0, 0xffd0e6, 0x8a6cff, 0x12081a, 0xff6fb0, 0xffb0d4},
    {"Graphite", 0x101216, 0x2a2e36, 0x7a8494, 0xd0d6e0, 0x505a6c, 0x0a0c10, 0x9aa8c0, 0xc8d2e4},
};

static const int8_t SINE[64] = {
    0,    12,   25,   37,   49,   60,   71,   81,  90,  98,  106,  112,  117,  122,  125,  126,
    127,  126,  125,  122,  117,  112,  106,  98,  90,  81,  71,   60,   49,   37,   25,   12,
    0,    -12,  -25,  -37,  -49,  -60,  -71,  -81, -90, -98, -106, -112, -117, -122, -125, -126,
    -127, -126, -125, -122, -117, -112, -106, -98, -90, -81, -71,  -60,  -49,  -37,  -25,  -12,
};

/* The sine of `x` along waves `length` pixels long, times `size` pixels;
 * `shift` is in 64ths of a wave. Between the table's points, a line. */
static int32_t wave(uint32_t x, uint32_t length, uint32_t shift, int32_t size)
{
    const uint32_t phase = x * 64 * 256 / length + shift * 256; /* a full turn is 64 * 256 */
    const int32_t a = SINE[(phase >> 8) & 63], b = SINE[((phase >> 8) + 1) & 63];
    return (a * 256 + (b - a) * (int32_t)(phase & 255)) * size / (127 * 256);
}

static uint32_t mix(uint32_t under, uint32_t over, uint32_t alpha)
{
    const uint32_t inverse = 255 - alpha;
    const uint32_t r = (((under >> 16) & 0xff) * inverse + ((over >> 16) & 0xff) * alpha) / 255;
    const uint32_t g = (((under >> 8) & 0xff) * inverse + ((over >> 8) & 0xff) * alpha) / 255;
    const uint32_t b = ((under & 0xff) * inverse + (over & 0xff) * alpha) / 255;
    return r << 16 | g << 8 | b;
}

/* `a` turns into `b` as `t` goes from 0 to `range`. */
static uint32_t between(uint32_t a, uint32_t b, uint32_t t, uint32_t range)
{
    return mix(a, b, t * 255 / range);
}

void aurora_draw(uint32_t *pixels, uint32_t width, uint32_t height, uint32_t zoom, size_t theme)
{
    const struct aurora_theme *t = &aurora_themes[theme];
    const int32_t h = (int32_t)(height * zoom);
    const int32_t tall = h / 5; /* how far the light reaches up */
    for (uint32_t column = 0; column < width; column++) {
        const uint32_t x = column * zoom;
        /* Two curtains of light in soft vertical rays, and the hills. */
        const int32_t high = h * 30 / 100 + wave(x, 760, 0, h / 16) + wave(x, 230, 9, h / 50);
        const int32_t low = h * 44 / 100 + wave(x, 520, 20, h / 22);
        const int32_t hills = h * 84 / 100 + wave(x, 610, 5, h / 28) + wave(x, 170, 30, h / 90);
        const int32_t rays = 128 + wave(x, 61, 3, 20) + wave(x, 23, 11, 12); /* 96..160 */
        for (uint32_t row = 0; row < height; row++) {
            const int32_t y = (int32_t)(row * zoom);
            uint32_t c = between(t->sky_top, t->sky_bottom, (uint32_t)y, (uint32_t)h);
            /* Stars, scattered by a hash of the position. */
            const uint32_t hash = (x * 73856093u) ^ ((uint32_t)y * 19349663u);
            if (y < hills && hash % 997u == 0) {
                c = mix(c, 0xffffff, 120 + hash % 135u);
            }
            if (y <= high && y > high - tall) {
                c = mix(c, y > high - 6 ? t->high_edge : t->high,
                        (uint32_t)(150 * (tall - (high - y)) / tall * rays / 160));
            } else if (y > high && y < high + 14) {
                c = mix(c, t->high, (uint32_t)(150 * (14 - (y - high)) / 14 * rays / 160));
            }
            if (y <= low && y > low - tall / 2) {
                c = mix(c, t->low,
                        (uint32_t)(90 * (tall / 2 - (low - y)) / (tall / 2) * rays / 160));
            } else if (y > low && y < low + 40) {
                c = mix(c, t->low, (uint32_t)(90 * (40 - (y - low)) / 40 * rays / 160));
            }
            if (y >= hills) {
                c = between(t->hills, mix(t->hills, 0, 140), (uint32_t)(y - hills),
                            (uint32_t)(h - hills + 1));
            }
            pixels[(size_t)row * width + column] = c;
        }
    }
}
