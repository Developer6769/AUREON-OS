/*
 * tests/unit/test_text_tools.c - Host tests for lib/text_tools.c.
 */
#include "lib/text_tools.h"

#include "unit_test.h"

#include <string.h>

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
    UNIT_TEST_MAIN_END("text_tools");
}
