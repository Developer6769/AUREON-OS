/*
 * tests/unit/test_line_style.c - Host tests for lib/text/line_style.c.
 */
#include "lib/text/line_style.h"
#include "unit_test.h"

#include <string.h>

/* Feed `text` from the start of a line; `expected` has 'T' under every
 * character that must be a tag, '.' elsewhere. */
static void check_styles(const char *text, const char *expected)
{
    struct line_styler styler;
    line_styler_init(&styler);
    CHECK_EQ(strlen(text), strlen(expected));
    for (size_t i = 0; text[i] != '\0'; i++) {
        const enum line_style want = expected[i] == 'T' ? LINE_STYLE_TAG : LINE_STYLE_TEXT;
        const enum line_style got = line_styler_next(&styler, text[i]);
        if (got != want) {
            fprintf(stderr, "    \"%s\": character %zu has the wrong style\n", text, i);
        }
        CHECK_EQ(got, want);
    }
}

static void test_tags(void)
{
    check_styles("[pci] 6 found", "TTTTT........");
    check_styles("[] x", "TT..");
    check_styles("no tag [x]", "..........");
    check_styles(" [x]", "....");
    check_styles("[x] [y]", "TTT....");
    /* An unclosed tag runs to the end of the line, and no further. */
    check_styles("[open\nnext", "TTTTT.....");
    /* Every line starts afresh. */
    check_styles("[a] 1\n[bb] 2\nplain\n[c]", "TTT...TTTT.........TTT");
    /* A newline inside a tag ends it. */
    check_styles("[a\n]", "TT..");
    /* Backspaces and carriage returns do not move the line start. */
    check_styles("\r[a]", ".TTT");
    check_styles("\b[a]", ".TTT");
    check_styles("[a\b]", "TT.T");
}

int main(void)
{
    test_tags();
    UNIT_TEST_MAIN_END("line_style");
}
