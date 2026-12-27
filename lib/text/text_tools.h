/*
 * lib/text/text_tools.h - What the shell's text commands compute: counts (wc),
 * the first and last lines (head, tail), matching lines (grep) and hex
 * dump lines (hexdump).
 *
 * Text is bytes; a line ends at '\n' or at the end of the data. Pure
 * computation, also compiled into the host-side unit tests
 * (tests/unit/test_text_tools.c).
 */
#ifndef AUREON_LIB_TEXT_TOOLS_H
#define AUREON_LIB_TEXT_TOOLS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define TEXT_HEXDUMP_LINE 79 /* bytes text_hexdump_line() writes, with the NUL */

struct text_counts {
    size_t lines; /* '\n' characters, as wc counts them */
    size_t words; /* runs of non-space characters */
    size_t bytes;
};

struct text_counts text_count(const char *data, size_t size);

/* Bytes in the first `lines` lines (all of them if fewer). */
size_t text_head(const char *data, size_t size, size_t lines);

/* Where the last `lines` lines start (0 if there are no more). A final
 * '\n' ends the last line rather than starting an empty one. */
size_t text_tail(const char *data, size_t size, size_t lines);

/* Whether `pattern` occurs in line[0 .. length), case ignored if asked.
 * An empty pattern matches every line. */
bool text_contains(const char *line, size_t length, const char *pattern, bool ignore_case);

/* "00000010  48 65 6c 6c 6f 0a ...  |Hello.|" for up to 16 bytes at
 * `offset`. */
void text_hexdump_line(char out[TEXT_HEXDUMP_LINE], uint64_t offset, const uint8_t *data,
                       size_t count);

/* A line of a text: `length` bytes at `start`, without its '\n'. */
struct text_line {
    const char *start;
    size_t length;
};

/* The lines of data[0 .. size), up to `max` of them; returns how many
 * there are (which may be more than `max`). A final '\n' ends the last
 * line rather than starting an empty one. */
size_t text_split_lines(const char *data, size_t size, struct text_line *lines, size_t max);

enum text_sort_flags {
    TEXT_SORT_REVERSE = 1, /* largest first */
    TEXT_SORT_NUMERIC = 2, /* by the number each line starts with */
    TEXT_SORT_FOLD = 4,    /* case ignored */
};

/* Sort `count` lines (bytewise unless the flags say otherwise); equal
 * lines keep their order. `scratch` holds `count` lines while it works. */
void text_sort_lines(struct text_line *lines, size_t count, struct text_line *scratch,
                     unsigned int flags);

/* Whether two lines are equal, case ignored if asked. */
bool text_lines_equal(struct text_line a, struct text_line b, bool ignore_case);

#endif /* AUREON_LIB_TEXT_TOOLS_H */
