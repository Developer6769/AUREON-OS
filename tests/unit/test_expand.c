/*
 * tests/unit/test_expand.c - Host tests for lib/text/expand.c.
 */
#include "lib/text/expand.h"

#include "unit_test.h"

#include <string.h>

static const char *lookup(void *context, const char *name, size_t length)
{
    (void)context;
    if (length == 4 && memcmp(name, "NAME", 4) == 0) {
        return "world";
    }
    if (length == 1 && memcmp(name, "X", 1) == 0) {
        return "1";
    }
    if (length == 5 && memcmp(name, "EMPTY", 5) == 0) {
        return "";
    }
    if (length == 1 && name[0] == '?') {
        return "42";
    }
    return NULL;
}

static const char *expand(const char *in)
{
    static char out[64];
    if (expand_variables(in, out, sizeof out, lookup, NULL) != EXPAND_OK) {
        return "(error)";
    }
    return out;
}

int main(void)
{
    CHECK_EQ(strcmp(expand(""), ""), 0);
    CHECK_EQ(strcmp(expand("plain text"), "plain text"), 0);
    CHECK_EQ(strcmp(expand("hello $NAME"), "hello world"), 0);
    CHECK_EQ(strcmp(expand("$NAME!"), "world!"), 0);
    CHECK_EQ(strcmp(expand("${NAME}s"), "worlds"), 0);
    CHECK_EQ(strcmp(expand("$NAMEs"), ""), 0); /* NAMEs is another variable */
    CHECK_EQ(strcmp(expand("$X+$X"), "1+1"), 0);
    CHECK_EQ(strcmp(expand("a${EMPTY}b"), "ab"), 0);
    CHECK_EQ(strcmp(expand("[$UNSET]"), "[]"), 0);
    CHECK_EQ(strcmp(expand("cost $5"), "cost $5"), 0); /* not a name */
    CHECK_EQ(strcmp(expand("end $"), "end $"), 0);
    CHECK_EQ(strcmp(expand("\\$NAME"), "$NAME"), 0);
    CHECK_EQ(strcmp(expand("a\\b"), "a\\b"), 0);
    CHECK_EQ(strcmp(expand("\"$NAME\""), "\"world\""), 0);
    CHECK_EQ(strcmp(expand("${}"), "(error)"), 0);
    CHECK_EQ(strcmp(expand("${NAME"), "(error)"), 0);
    CHECK_EQ(strcmp(expand("${1x}"), "(error)"), 0);

    /* Exactly full, then one over. */
    char out[6];
    CHECK_EQ(expand_variables("$NAME", out, 6, lookup, NULL), EXPAND_OK);
    CHECK_EQ(strcmp(out, "world"), 0);
    CHECK_EQ(expand_variables("$NAME", out, 5, lookup, NULL), EXPAND_TOO_LONG);
    CHECK_EQ(expand_variables("abcdef", out, 6, lookup, NULL), EXPAND_TOO_LONG);
    CHECK_EQ(expand_variables("", out, 1, lookup, NULL), EXPAND_OK);

    CHECK_EQ(expand_valid_name("A_1", 3), 1);
    CHECK_EQ(expand_valid_name("_", 1), 1);
    CHECK_EQ(expand_valid_name("1A", 2), 0);
    CHECK_EQ(expand_valid_name("A-B", 3), 0);
    CHECK_EQ(expand_valid_name("", 0), 0);
    /* $? is the last exit status. */
    CHECK_EQ(strcmp(expand("status $?."), "status 42."), 0);
    CHECK_EQ(strcmp(expand("$?$?"), "4242"), 0);
    CHECK_EQ(strcmp(expand("\\$?"), "$?"), 0);
    UNIT_TEST_MAIN_END("expand");
}
