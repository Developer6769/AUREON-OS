/*
 * lib/number/decimal.h - Decimal numbers with 15 digits, as calculators and
 * spreadsheets show them: 0.1 + 0.2 is 0.3. Integer maths only, for programs
 * without an FPU.
 *
 * A result is rounded to 15 digits, half away from zero. Pure computation, also
 * compiled into the host-side unit tests (tests/unit/test_decimal.c).
 */
#ifndef AUREON_LIB_DECIMAL_H
#define AUREON_LIB_DECIMAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define DECIMAL_DIGITS    15
#define DECIMAL_TEXT_SIZE 32 /* room for any text of decimal_format() */

/* digits * 10^power. Zero has power 0; other numbers have a last digit that is
 * not 0, so equal numbers are equal in both. */
struct decimal {
    int64_t digits; /* under 10^15, either sign */
    int32_t power;  /* -300 to 300: smaller numbers are 0, larger ones no number */
    bool wrong;     /* no number: a division by zero, or too large; so is all made of it */
};

struct decimal decimal_from(int64_t value);
struct decimal decimal_add(struct decimal a, struct decimal b);
struct decimal decimal_subtract(struct decimal a, struct decimal b);
struct decimal decimal_multiply(struct decimal a, struct decimal b);
struct decimal decimal_divide(struct decimal a, struct decimal b);

/* The root of a number that is not negative. */
struct decimal decimal_root(struct decimal a);

/* To so many digits after the point (negative: before it). */
struct decimal decimal_round(struct decimal a, int places);

/* -1, 0 or 1: `a` is smaller, equal or larger. Neither may be wrong. */
int decimal_compare(struct decimal a, struct decimal b);

/* The number at the start of `text`: 12, -0.5, .5, 1e-3. How many characters it
 * takes; 0 if there is none. */
size_t decimal_parse(const char *text, struct decimal *out);

/* "-1234.5"; "1.5e+20" when it would be longer than 16 digits; "Error". */
void decimal_format(struct decimal a, char out[DECIMAL_TEXT_SIZE]);

#endif /* AUREON_LIB_DECIMAL_H */
