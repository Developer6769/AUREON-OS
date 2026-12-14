/*
 * tests/unit/test_cmdline.c - Host tests for kernel/cmdline.c.
 */
#include "kernel/cmdline.h"
#include "unit_test.h"

#include <stdlib.h>
#include <string.h>

/* Look up `key` and check presence and, if present, the exact value. */
static void check_find(const char *cmdline, const char *key, bool expect_found,
                       const char *expect_value)
{
    const char *value = NULL;
    size_t value_length = 0;
    const bool found = cmdline_find(cmdline, key, &value, &value_length);

    CHECK_EQ(found, expect_found);
    if (found && expect_found) {
        CHECK_EQ(value_length, strlen(expect_value));
        CHECK_EQ(strncmp(value, expect_value, value_length), 0);
    }
}

static void test_basic_lookup(void)
{
    check_find("selftest=fault-ud", "selftest", true, "fault-ud");
    check_find("a=1 b=2 c=3", "a", true, "1");
    check_find("a=1 b=2 c=3", "b", true, "2");
    check_find("a=1 b=2 c=3", "c", true, "3");
    check_find("a=1 b=2 c=3", "d", false, NULL);
}

static void test_bare_and_empty_values(void)
{
    check_find("verbose", "verbose", true, "");
    check_find("x=1 verbose y=2", "verbose", true, "");
    check_find("key=", "key", true, "");
    /* Only the first '=' separates key and value. */
    check_find("key=a=b", "key", true, "a=b");
}

static void test_no_partial_matches(void)
{
    /* A key must match a whole option name, not a prefix or suffix. */
    check_find("selftests=1", "selftest", false, NULL);
    check_find("xselftest=1", "selftest", false, NULL);
    check_find("self=1", "selftest", false, NULL);
    /* The value of another option is not a key. */
    check_find("a=selftest", "selftest", false, NULL);
}

static void test_spacing_and_duplicates(void)
{
    check_find("   a=1    b=2   ", "b", true, "2");
    check_find("", "a", false, NULL);
    check_find("     ", "a", false, NULL);
    /* The first occurrence wins. */
    check_find("a=first a=second", "a", true, "first");
}

static void test_invalid_arguments(void)
{
    CHECK_EQ(cmdline_find(NULL, "a", NULL, NULL), false);
    CHECK_EQ(cmdline_find("a=1", NULL, NULL, NULL), false);
    CHECK_EQ(cmdline_find("a=1", "", NULL, NULL), false);
    CHECK_EQ(cmdline_find("a=1", "a=1", NULL, NULL), false);
    CHECK_EQ(cmdline_find("a b", "a b", NULL, NULL), false);
    /* NULL outputs are allowed when only presence matters. */
    CHECK_EQ(cmdline_find("a=1", "a", NULL, NULL), true);
}

static void test_value_equals(void)
{
    CHECK_EQ(cmdline_value_equals("selftest=fault-ud", "selftest", "fault-ud"), true);
    CHECK_EQ(cmdline_value_equals("selftest=fault-ud", "selftest", "fault-u"), false);
    CHECK_EQ(cmdline_value_equals("selftest=fault-u", "selftest", "fault-ud"), false);
    CHECK_EQ(cmdline_value_equals("selftest=fault-ud", "selftest", NULL), false);
    CHECK_EQ(cmdline_value_equals("other=fault-ud", "selftest", "fault-ud"), false);
    CHECK_EQ(cmdline_value_equals("verbose", "verbose", ""), true);
}

static void test_unterminated_input_is_bounded(void)
{
    /* A buffer of CMDLINE_MAX_LENGTH bytes with no NUL anywhere. Reading one
     * byte past it would be caught by AddressSanitizer. */
    char *buffer = malloc(CMDLINE_MAX_LENGTH);
    CHECK_EQ(buffer != NULL, true);
    if (buffer == NULL) {
        return;
    }
    memset(buffer, 'x', CMDLINE_MAX_LENGTH);
    memcpy(buffer, "a=1 ", 4);

    check_find(buffer, "a", true, "1");
    check_find(buffer, "missing", false, NULL);
    free(buffer);
}

int main(void)
{
    test_basic_lookup();
    test_bare_and_empty_values();
    test_no_partial_matches();
    test_spacing_and_duplicates();
    test_invalid_arguments();
    test_value_equals();
    test_unterminated_input_is_bounded();
    UNIT_TEST_MAIN_END("cmdline");
}
