/*
 * lib/text/expr.h - Evaluate integer expressions for the calc command:
 * 64-bit two's complement arithmetic with C's operators and precedence.
 *
 *   numbers   123, 0x7f, 0b101, 0o17, 'A'
 *   unary     -  +  ~  !
 *   binary    * / %   + -   << >>   < <= > >=   == !=   &   ^   |   && ||
 *   grouping  ( )
 *
 * Results wrap like unsigned arithmetic; dividing by zero, or INT64_MIN by
 * -1, is an error. Pure computation, also compiled into the host-side unit
 * tests (tests/unit/test_expr.c).
 */
#ifndef AUREON_LIB_EXPR_H
#define AUREON_LIB_EXPR_H

#include <stddef.h>
#include <stdint.h>

enum expr_error {
    EXPR_OK = 0,
    EXPR_SYNTAX,           /* an unexpected character, or a missing operand */
    EXPR_UNBALANCED,       /* a ( without its ), or the other way */
    EXPR_NUMBER_TOO_LARGE, /* a literal over 64 bits */
    EXPR_DIVIDE_BY_ZERO,   /* x / 0, x % 0, or INT64_MIN / -1 */
    EXPR_TOO_DEEP,         /* nested too far */
};

struct expr_result {
    enum expr_error error;
    int64_t value;   /* if EXPR_OK */
    size_t position; /* if not: the offset in the text where it went wrong */
};

struct expr_result expr_evaluate(const char *text);

/* "syntax error", "division by zero", ... */
const char *expr_error_name(enum expr_error error);

#endif /* AUREON_LIB_EXPR_H */
