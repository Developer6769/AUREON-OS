/*
 * lib/text_tools.h - What the shell's text commands compute: counts (wc),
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

#endif /* AUREON_LIB_TEXT_TOOLS_H */
