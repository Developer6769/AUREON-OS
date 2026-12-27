/*
 * tests/unit/test_text_tools.c - Host tests for lib/text/text_tools.c.
 */
#include "lib/text/text_tools.h"

#include "unit_test.h"

#include <string.h>

/* The sorted lines joined with ',', for comparing. */
static const char *sorted(const char *text, unsigned int flags)
{
    static char out[256];
    struct text_line lines[16], scratch[16];
    const size_t n = text_split_lines(text, strlen(text), lines, 16);
    text_sort_lines(lines, n, scratch, flags);
    size_t used = 0;
    for (size_t i = 0; i < n; i++) {
        if (i > 0) {
            out[used++] = ',';
        }
        memcpy(out + used, lines[i].start, lines[i].length);
        used += lines[i].length;
    }
    out[used] = '\0';
    return out;
}

static void test_sort(void)
{
    struct text_line lines[4];
    CHECK_EQ(text_split_lines("", 0, lines, 4), 0);
    CHECK_EQ(text_split_lines("a\n", 2, lines, 4), 1);
    CHECK_EQ(text_split_lines("a\n\nbc", 5, lines, 4), 3);
    CHECK_EQ(lines[1].length, 0);
    CHECK_EQ(lines[2].length, 2);
    CHECK_EQ(lines[2].start[0], 'b');
    CHECK_EQ(text_split_lines("1\n2\n3\n4\n5\n6\n", 12, lines, 4), 6); /* counts past max */

    CHECK_EQ(strcmp(sorted("pear\napple\nfig\n", 0), "apple,fig,pear"), 0);
    CHECK_EQ(strcmp(sorted("pear\napple\nfig\n", TEXT_SORT_REVERSE), "pear,fig,apple"), 0);
    CHECK_EQ(strcmp(sorted("b\nB\na\nA\n", 0), "A,B,a,b"), 0);
    CHECK_EQ(strcmp(sorted("b\nB\na\nA\n", TEXT_SORT_FOLD), "a,A,b,B"), 0); /* stable */
    CHECK_EQ(strcmp(sorted("10\n9\n100\n-5\nx\n", 0), "-5,10,100,9,x"), 0);
    CHECK_EQ(strcmp(sorted("10\n9\n100\n-5\nx\n", TEXT_SORT_NUMERIC), "-5,x,9,10,100"), 0);
    CHECK_EQ(
        strcmp(sorted("  3 c\n1 a\n2 b\n", TEXT_SORT_NUMERIC | TEXT_SORT_REVERSE), "  3 c,2 b,1 a"),
        0);
    CHECK_EQ(strcmp(sorted("ab\na\nabc\n", 0), "a,ab,abc"), 0);
    CHECK_EQ(strcmp(sorted("one\n", 0), "one"), 0);
    CHECK_EQ(strcmp(sorted("99999999999999999999999\n5\n", TEXT_SORT_NUMERIC),
                    "5,99999999999999999999999"),
             0);
    /* Every order of 5 distinct lines sorts the same. */
    const char *words[5] = {"e", "d", "c", "b", "a"};
    for (unsigned int perm = 0; perm < 120; perm++) {
        char text[16];
        bool used[5] = {false};
        unsigned int code = perm;
        size_t at = 0;
        for (unsigned int slots = 5; slots > 0; slots--) {
            unsigned int pick = code % slots, k = 0;
            code /= slots;
            for (;; k++) {
                if (!used[k] && pick-- == 0) {
                    break;
                }
            }
            used[k] = true;
            text[at++] = words[k][0];
            text[at++] = '\n';
        }
        text[at] = '\0';
        CHECK_EQ(strcmp(sorted(text, 0), "a,b,c,d,e"), 0);
    }

    const struct text_line x = {"Hello", 5}, y = {"hello", 5}, z = {"hell", 4};
    CHECK_EQ(text_lines_equal(x, y, false), false);
    CHECK_EQ(text_lines_equal(x, y, true), true);
    CHECK_EQ(text_lines_equal(y, z, true), false);
}

int main(void)
{
    const char text[] = "one two\n  three\n\nfour five six\nlast";
    const size_t size = sizeof text - 1;
    struct text_counts c = text_count(text, size);
    CHECK_EQ(c.lines, 4);
    CHECK_EQ(c.words, 7);
    CHECK_EQ(c.bytes, size);
    c = text_count("", 0);
    CHECK_EQ(c.lines + c.words + c.bytes, 0);
    c = text_count(" \t\r\n", 4);
    CHECK_EQ(c.words, 0);
    CHECK_EQ(c.lines, 1);

    CHECK_EQ(text_head(text, size, 0), 0);
    CHECK_EQ(text_head(text, size, 1), 8);
    CHECK_EQ(text_head(text, size, 3), 17);
    CHECK_EQ(text_head(text, size, 5), size);
    CHECK_EQ(text_head(text, size, 100), size);

    CHECK_EQ(text_tail(text, size, 0), size);
    CHECK_EQ(strcmp(text + text_tail(text, size, 1), "last"), 0);
    CHECK_EQ(strcmp(text + text_tail(text, size, 2), "four five six\nlast"), 0);
    CHECK_EQ(text_tail(text, size, 5), 0);
    CHECK_EQ(text_tail(text, size, 50), 0);
    const char ended[] = "a\nb\nc\n";
    CHECK_EQ(strcmp(ended + text_tail(ended, 6, 1), "c\n"), 0);
    CHECK_EQ(strcmp(ended + text_tail(ended, 6, 2), "b\nc\n"), 0);
    CHECK_EQ(text_tail(ended, 6, 3), 0);
    CHECK_EQ(text_tail("", 0, 3), 0);

    CHECK_EQ(text_contains("Hello World", 11, "World", false), true);
    CHECK_EQ(text_contains("Hello World", 11, "world", false), false);
    CHECK_EQ(text_contains("Hello World", 11, "wORLD", true), true);
    CHECK_EQ(text_contains("Hello World", 5, "World", false), false); /* past the length */
    CHECK_EQ(text_contains("Hello", 5, "", false), true);
    CHECK_EQ(text_contains("", 0, "x", false), false);
    CHECK_EQ(text_contains("aab", 3, "ab", false), true);

    char line[TEXT_HEXDUMP_LINE];
    const uint8_t bytes[] = "Hello, world!\n\x01\xff"
                            "extra";
    text_hexdump_line(line, 0x10, bytes, 16);
    CHECK_EQ(strcmp(line, "00000010  48 65 6c 6c 6f 2c 20 77  6f 72 6c 64 21 0a 01 ff  "
                          "|Hello, world!...|"),
             0);
    CHECK_EQ(strlen(line) + 1, TEXT_HEXDUMP_LINE);
    text_hexdump_line(line, 0x123456789, bytes, 3);
    /* 13 empty columns of 3, the extra space in the middle, and 2 more. */
    char expected[TEXT_HEXDUMP_LINE];
    snprintf(expected, sizeof expected, "23456789  48 65 6c%*s|Hel|", 13 * 3 + 1 + 2, "");
    CHECK_EQ(strcmp(line, expected), 0);
    test_sort();
    UNIT_TEST_MAIN_END("text_tools");
}
