/*
 * tests/unit/test_expr.c - Host tests for lib/text/expr.c.
 */
#include "lib/text/expr.h"

#include "unit_test.h"

#include <stdint.h>
#include <string.h>

static int64_t value(const char *text)
{
    const struct expr_result r = expr_evaluate(text);
    CHECK_EQ(r.error, EXPR_OK);
    return r.value;
}

static void error_at(const char *text, enum expr_error error, size_t position)
{
    const struct expr_result r = expr_evaluate(text);
    CHECK_EQ(r.error, error);
    CHECK_EQ(r.position, position);
}

int main(void)
{
    /* Numbers. */
    CHECK_EQ(value("0"), 0);
    CHECK_EQ(value("42"), 42);
    CHECK_EQ(value("  7  "), 7);
    CHECK_EQ(value("0x7f"), 127);
    CHECK_EQ(value("0XFF"), 255);
    CHECK_EQ(value("0b1010"), 10);
    CHECK_EQ(value("0o17"), 15);
    CHECK_EQ(value("1_000_000"), 1000000);
    CHECK_EQ(value("'A'"), 65);
    CHECK_EQ(value("18446744073709551615"), -1); /* UINT64_MAX wraps */
    CHECK_EQ(value("0xffffffffffffffff"), -1);

    /* Precedence and grouping, as in C. */
    CHECK_EQ(value("2 + 3 * 4"), 14);
    CHECK_EQ(value("(2 + 3) * 4"), 20);
    CHECK_EQ(value("10 - 3 - 2"), 5); /* left to right */
    CHECK_EQ(value("100 / 10 / 5"), 2);
    CHECK_EQ(value("1 << 4 + 1"), 32);
    CHECK_EQ(value("6 & 3 | 8"), 10);
    CHECK_EQ(value("1 | 2 ^ 3 & 4"), 3);
    CHECK_EQ(value("1 + 2 == 3"), 1);
    CHECK_EQ(value("3 < 2 == 0"), 1);
    CHECK_EQ(value("0 || 1 && 0"), 0);
    CHECK_EQ(value("((((1))))"), 1);

    /* Unary operators. */
    CHECK_EQ(value("-5"), -5);
    CHECK_EQ(value("--5"), 5);
    CHECK_EQ(value("-(2 + 3)"), -5);
    CHECK_EQ(value("+3"), 3);
    CHECK_EQ(value("~0"), -1);
    CHECK_EQ(value("!0"), 1);
    CHECK_EQ(value("!7"), 0);
    CHECK_EQ(value("2 * -3"), -6);

    /* Signed division, remainder, shifts and comparisons. */
    CHECK_EQ(value("-7 / 2"), -3);
    CHECK_EQ(value("-7 % 2"), -1);
    CHECK_EQ(value("7 % -2"), 1);
    CHECK_EQ(value("-16 >> 2"), -4);
    CHECK_EQ(value("-1 >> 70"), -1);
    CHECK_EQ(value("1 << 64"), 0);
    CHECK_EQ(value("1 << 63"), INT64_MIN);
    CHECK_EQ(value("-1 < 0"), 1);
    CHECK_EQ(value("5 >= 5"), 1);
    CHECK_EQ(value("5 > 5"), 0);
    CHECK_EQ(value("4 <= 3"), 0);
    CHECK_EQ(value("4 != 3"), 1);

    /* Wrapping, never undefined. */
    CHECK_EQ(value("9223372036854775807 + 1"), INT64_MIN);
    CHECK_EQ(value("-9223372036854775807 - 2"), INT64_MAX);
    CHECK_EQ(value("0x100000000 * 0x100000000"), 0);
    CHECK_EQ(value("-(1 << 63)"), INT64_MIN);

    /* Errors, with where they are. */
    error_at("", EXPR_SYNTAX, 0);
    error_at("1 +", EXPR_SYNTAX, 3);
    error_at("1 + * 2", EXPR_SYNTAX, 4);
    error_at("2 x", EXPR_SYNTAX, 2);
    error_at("12abc", EXPR_SYNTAX, 2);
    error_at("0x", EXPR_SYNTAX, 2);
    error_at("0b102", EXPR_SYNTAX, 4);
    error_at("'A", EXPR_SYNTAX, 0);
    error_at("(1 + 2", EXPR_UNBALANCED, 0);
    error_at("1 + 2)", EXPR_UNBALANCED, 5);
    error_at(")", EXPR_UNBALANCED, 0);
    error_at("18446744073709551616", EXPR_NUMBER_TOO_LARGE, 19);
    error_at("1 / 0", EXPR_DIVIDE_BY_ZERO, 2);
    error_at("5 % (3 - 3)", EXPR_DIVIDE_BY_ZERO, 2);
    error_at("(1 << 63) / -1", EXPR_DIVIDE_BY_ZERO, 10);
    char deep[200];
    for (int i = 0; i < 100; i++) {
        deep[i] = '(';
    }
    deep[100] = '1';
    deep[101] = '\0';
    CHECK_EQ(expr_evaluate(deep).error, EXPR_TOO_DEEP);
    CHECK_EQ(expr_evaluate("-------------------------------------------------------------------"
                           "-----------------1")
                 .error,
             EXPR_TOO_DEEP);

    CHECK_EQ(strcmp(expr_error_name(EXPR_DIVIDE_BY_ZERO), "division by zero"), 0);
    CHECK_EQ(strcmp(expr_error_name(EXPR_SYNTAX), "syntax error"), 0);
    UNIT_TEST_MAIN_END("expr");
}
