/*
 * tests/unit/test_decimal.c - Host-side tests of lib/number/decimal.c.
 */
#include "lib/number/decimal.h"
#include "unit_test.h"

#include <string.h>

static struct decimal number(const char *text)
{
    struct decimal d = {0, 0, true};
    CHECK_EQ(decimal_parse(text, &d), strlen(text));
    return d;
}

static void check_shown(struct decimal d, const char *expected)
{
    char text[DECIMAL_TEXT_SIZE];
    decimal_format(d, text);
    if (strcmp(text, expected) != 0) {
        printf("shown as %s, not %s\n", text, expected);
    }
    CHECK_EQ(strcmp(text, expected), 0);
}

static void check(const char *a, char operator, const char * b, const char *expected)
{
    const struct decimal x = number(a), y = number(b);
    check_shown(operator== '+'   ? decimal_add(x, y)
                : operator== '-' ? decimal_subtract(x, y)
                : operator== '*' ? decimal_multiply(x, y)
                                 : decimal_divide(x, y),
                expected);
}

int main(void)
{
    /* Text and back. */
    static const char *const same[] = {
        "0",       "7",        "-1234.5", "0.000001",        "1000000000000000",       "1e+16",
        "1.5e+20", "-2.5e-07", "0.1",     "123456789012345", "0.00000123456789012345", "1e+300"};
    for (size_t i = 0; i < sizeof same / sizeof same[0]; i++) {
        check_shown(number(same[i]), same[i]);
    }
    check_shown(number(".50"), "0.5");
    check_shown(number("007."), "7");
    check_shown(number("-0"), "0");
    check_shown(number("1234567890123455"), "1234567890123460");
    check_shown(number("99999999999999999999999"), "1e+23");
    check_shown(number("1e999"), "Error");
    check_shown(number("1e-999"), "0");
    check_shown(decimal_from(INT64_MIN), "-9.22337203685478e+18");
    struct decimal d;
    CHECK_EQ(decimal_parse("12e", &d), 2);
    CHECK_EQ(decimal_parse("1.2.3", &d), 3);
    CHECK_EQ(decimal_parse(".", &d), 0);
    CHECK_EQ(decimal_parse("-x", &d), 0);

    check("0.1", '+', "0.2", "0.3");
    check("1", '-', "0.9", "0.1");
    check("5", '-', "5", "0");
    check("999999999999999", '+', "1", "1000000000000000");
    check("1", '-', "1e-20", "1");
    check("10000000000000.5", '-', "0.0000001", "10000000000000.5");
    check("1e300", '+', "-1e-300", "1e+300");
    check("1.1", '*', "1.1", "1.21");
    check("999999999999999", '*', "999999999999999", "9.99999999999998e+29");
    check("-0.00001", '*', "100000", "-1");
    check("1e200", '*', "1e200", "Error");
    check("1", '/', "3", "0.333333333333333");
    check("2", '/', "3", "0.666666666666667");
    check("-10", '/', "4", "-2.5");
    check("1", '/', "0", "Error");
    check("0", '/', "5", "0");

    check_shown(decimal_root(number("2")), "1.4142135623731"); /* ...30950: a last 0 */
    check_shown(decimal_root(number("0.01")), "0.1");
    check_shown(decimal_root(number("1000000")), "1000");
    check_shown(decimal_root(number("999999999999999e1")), "99999999.9999999"); /* ...94999 */
    check_shown(decimal_root(number("0")), "0");
    check_shown(decimal_root(number("-1")), "Error");

    check_shown(decimal_round(number("2.345"), 2), "2.35");
    check_shown(decimal_round(number("-2.5"), 0), "-3");
    check_shown(decimal_round(number("1250"), -2), "1300");
    check_shown(decimal_round(number("49"), -2), "0");
    check_shown(decimal_round(number("0.4"), 0), "0");
    check_shown(decimal_round(number("1e-40"), 2), "0");
    check_shown(decimal_round(number("1.5"), 9), "1.5");

    CHECK_EQ(decimal_compare(number("1.10"), number("1.1")), 0);
    CHECK_EQ(decimal_compare(number("-3"), number("2")), -1);
    CHECK_EQ(decimal_compare(number("1e-300"), number("1.1e-299")), -1);
    CHECK_EQ(decimal_compare(number("100000000000001"), number("100000000000000")), 1);
    UNIT_TEST_MAIN_END("decimal");
}
