/*
 * tests/unit/test_format.c - Host tests for lib/format.c.
 */
#include "lib/format.h"
#include "unit_test.h"

#include <string.h>

/* Format `value` and check both the returned length and the produced text. */
static void check_hex(uint64_t value, unsigned int min_digits, const char *expected)
{
    char buffer[FORMAT_HEX_U64_BUFFER_SIZE];
    const size_t length = format_hex_u64(buffer, sizeof buffer, value, min_digits);

    CHECK_EQ(length, strlen(expected));
    CHECK_EQ(strcmp(buffer, expected), 0);
    if (strcmp(buffer, expected) != 0) {
        fprintf(stderr, "    got \"%s\", expected \"%s\"\n", buffer, expected);
    }
}

static void test_basic_values(void)
{
    check_hex(0, 0, "0x0");
    check_hex(0, 1, "0x0");
    check_hex(0x8, 1, "0x8");
    check_hex(0x10, 1, "0x10");
    check_hex(0xdeadbeef, 1, "0xdeadbeef");
    check_hex(UINT64_MAX, 1, "0xffffffffffffffff");
}

static void test_zero_padding(void)
{
    check_hex(0x8, 2, "0x08");
    check_hex(0x10, 4, "0x0010");
    check_hex(0, 16, "0x0000000000000000");
    check_hex(0xffffffff80000000ull, 16, "0xffffffff80000000");
    /* Padding never truncates a wider value. */
    check_hex(0x1234, 2, "0x1234");
    /* Requests above 16 digits are clamped to 16. */
    check_hex(0x1, 40, "0x0000000000000001");
}

static void test_buffer_too_small(void)
{
    char buffer[5] = {'x', 'x', 'x', 'x', 'x'};

    /* "0x1234" needs 7 bytes including the NUL. */
    CHECK_EQ(format_hex_u64(buffer, sizeof buffer, 0x1234, 1), 0);
    CHECK_EQ(buffer[0], '\0');
    /* Bytes past the first must be left untouched. */
    CHECK_EQ(buffer[1], 'x');
    CHECK_EQ(buffer[4], 'x');
}

static void test_exact_fit(void)
{
    char buffer[7];

    CHECK_EQ(format_hex_u64(buffer, sizeof buffer, 0x1234, 1), 6);
    CHECK_EQ(strcmp(buffer, "0x1234"), 0);
}

static void test_invalid_arguments(void)
{
    char buffer[1] = {'x'};

    CHECK_EQ(format_hex_u64(NULL, 19, 0x1, 1), 0);
    CHECK_EQ(format_hex_u64(buffer, 0, 0x1, 1), 0);
    CHECK_EQ(buffer[0], 'x'); /* size 0: must not write at all */
    CHECK_EQ(format_hex_u64(buffer, 1, 0x1, 1), 0);
    CHECK_EQ(buffer[0], '\0');
}

/* Format `value` in decimal and check both the returned length and the text. */
static void check_dec(uint64_t value, const char *expected)
{
    char buffer[FORMAT_DEC_U64_BUFFER_SIZE];
    const size_t length = format_dec_u64(buffer, sizeof buffer, value);

    CHECK_EQ(length, strlen(expected));
    CHECK_EQ(strcmp(buffer, expected), 0);
    if (strcmp(buffer, expected) != 0) {
        fprintf(stderr, "    got \"%s\", expected \"%s\"\n", buffer, expected);
    }
}

static void test_decimal_values(void)
{
    check_dec(0, "0");
    check_dec(7, "7");
    check_dec(10, "10");
    check_dec(65535, "65535");
    check_dec(1000000, "1000000");
    check_dec(UINT64_MAX, "18446744073709551615");
}

static void test_decimal_buffer_handling(void)
{
    char buffer[5] = {'x', 'x', 'x', 'x', 'x'};

    /* "12345" needs 6 bytes including the NUL. */
    CHECK_EQ(format_dec_u64(buffer, sizeof buffer, 12345), 0);
    CHECK_EQ(buffer[0], '\0');
    CHECK_EQ(buffer[1], 'x');
    CHECK_EQ(buffer[4], 'x');

    /* Exact fit. */
    CHECK_EQ(format_dec_u64(buffer, sizeof buffer, 1234), 4);
    CHECK_EQ(strcmp(buffer, "1234"), 0);

    char one[1] = {'x'};
    CHECK_EQ(format_dec_u64(NULL, 21, 1), 0);
    CHECK_EQ(format_dec_u64(one, 0, 1), 0);
    CHECK_EQ(one[0], 'x'); /* size 0: must not write at all */
    CHECK_EQ(format_dec_u64(one, 1, 1), 0);
    CHECK_EQ(one[0], '\0');
}

int main(void)
{
    test_basic_values();
    test_zero_padding();
    test_buffer_too_small();
    test_exact_fit();
    test_invalid_arguments();
    test_decimal_values();
    test_decimal_buffer_handling();
    UNIT_TEST_MAIN_END("format");
}
