/*
 * tests/unit/unit_test.h - Minimal host-side unit test support.
 *
 * Each tests/unit/test_*.c file is compiled into its own host executable that
 * includes the kernel code under test. Checks record failures and keep going,
 * so one run reports every broken expectation; UNIT_TEST_MAIN_END() turns the
 * result into the process exit status (0 = all passed).
 *
 * Kept deliberately small: no registration, no fixtures, no external library.
 */
#ifndef AUREON_TESTS_UNIT_TEST_H
#define AUREON_TESTS_UNIT_TEST_H

#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>

static int unit_test_checks;
static int unit_test_failures;

static inline void unit_test_check_u64(const char *file, int line, const char *expression,
                                       uint64_t actual, uint64_t expected)
{
    unit_test_checks++;
    if (actual != expected) {
        unit_test_failures++;
        fprintf(stderr,
                "%s:%d: FAIL: %s\n    expected 0x%016" PRIx64 "\n    actual   0x%016" PRIx64 "\n",
                file, line, expression, expected, actual);
    }
}

/* Compare two integer values of any width, printed in hexadecimal. */
#define CHECK_EQ(actual, expected)                                                                 \
    unit_test_check_u64(__FILE__, __LINE__, #actual " == " #expected, (uint64_t)(actual),          \
                        (uint64_t)(expected))

#define UNIT_TEST_MAIN_END(suite_name)                                                             \
    do {                                                                                           \
        printf("%s: %d checks, %d failed\n", (suite_name), unit_test_checks, unit_test_failures);  \
        return unit_test_failures == 0 ? 0 : 1;                                                    \
    } while (0)

#endif /* AUREON_TESTS_UNIT_TEST_H */
