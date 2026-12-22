/*
 * tests/unit/test_string.c - Host tests for lib/string.c.
 *
 * The kernel's functions are built here under other names, so that the
 * test program (and the sanitizers) keep the C library's own.
 */
#define memcpy  aureon_memcpy
#define memset  aureon_memset
#define memmove aureon_memmove
#define memcmp  aureon_memcmp
#define strlen  aureon_strlen
#define strcmp  aureon_strcmp
#include "lib/string.c"
#undef memcpy
#undef memset
#undef memmove
#undef memcmp
#undef strlen
#undef strcmp

#include "unit_test.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define SIZE 300

static uint8_t pattern(size_t i)
{
    return (uint8_t)(i * 7 + 3);
}

static void fill(uint8_t *b)
{
    for (size_t i = 0; i < SIZE; i++) {
        b[i] = pattern(i);
    }
}

/* Every length and alignment up to 70, with guard bytes either side. */
static void test_memcpy_memset(void)
{
    uint8_t src[SIZE], dst[SIZE];
    fill(src);
    for (size_t at = 0; at < 8; at++) {
        for (size_t n = 0; n <= 70; n++) {
            memset(dst, 0xee, sizeof dst);
            CHECK_EQ(aureon_memcpy(dst + at + 1, src + at, n) == dst + at + 1, true);
            CHECK_EQ(memcmp(dst + at + 1, src + at, n), 0);
            CHECK_EQ(dst[at], 0xee);
            CHECK_EQ(dst[at + 1 + n], 0xee);

            memset(dst, 0xee, sizeof dst);
            CHECK_EQ(aureon_memset(dst + at + 1, 0x1ab, n) == dst + at + 1, true);
            size_t same = 0;
            for (size_t i = 0; i < n; i++) {
                same += dst[at + 1 + i] == 0xab;
            }
            CHECK_EQ(same, n);
            CHECK_EQ(dst[at], 0xee);
            CHECK_EQ(dst[at + 1 + n], 0xee);
        }
    }
}

/* Overlapping both ways, against a plain copy through a spare buffer. */
static void test_memmove(void)
{
    uint8_t b[SIZE], expected[SIZE], spare[SIZE];
    for (size_t from = 0; from < 40; from += 3) {
        for (size_t to = 0; to < 40; to += 5) {
            for (size_t n = 0; n <= 200; n += 37) {
                fill(b);
                fill(expected);
                memcpy(spare, expected + from, n);
                memcpy(expected + to, spare, n);
                CHECK_EQ(aureon_memmove(b + to, b + from, n) == b + to, true);
                CHECK_EQ(memcmp(b, expected, SIZE), 0);
            }
        }
    }
}

static int sign(int x)
{
    return (x > 0) - (x < 0);
}

static void test_compare(void)
{
    CHECK_EQ(aureon_memcmp("abc", "abd", 0), 0);
    CHECK_EQ(aureon_memcmp("abc", "abc", 3), 0);
    CHECK_EQ(sign(aureon_memcmp("abc", "abd", 3)), -1);
    CHECK_EQ(sign(aureon_memcmp("\xff", "\x01", 1)), 1); /* bytes are unsigned */

    CHECK_EQ(aureon_strlen(""), 0);
    CHECK_EQ(aureon_strlen("aureon"), 6);
    CHECK_EQ(aureon_strcmp("", ""), 0);
    CHECK_EQ(aureon_strcmp("same", "same"), 0);
    CHECK_EQ(sign(aureon_strcmp("ab", "abc")), -1);
    CHECK_EQ(sign(aureon_strcmp("abc", "ab")), 1);
    CHECK_EQ(sign(aureon_strcmp("\xe9", "z")), 1);
}

int main(void)
{
    test_memcpy_memset();
    test_memmove();
    test_compare();
    UNIT_TEST_MAIN_END("string");
}
