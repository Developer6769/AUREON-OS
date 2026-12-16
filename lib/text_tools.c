/*
 * lib/text_tools.c - Text command computations. See text_tools.h.
 */
#include "lib/text_tools.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

static bool is_space(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

struct text_counts text_count(const char *data, size_t size)
{
    struct text_counts counts = {0, 0, size};
    bool in_word = false;
    for (size_t i = 0; i < size; i++) {
        if (data[i] == '\n') {
            counts.lines++;
        }
        if (is_space(data[i])) {
            in_word = false;
        } else if (!in_word) {
            in_word = true;
            counts.words++;
        }
    }
    return counts;
}

size_t text_head(const char *data, size_t size, size_t lines)
{
    if (lines == 0) {
        return 0;
    }
    for (size_t i = 0; i < size; i++) {
        if (data[i] == '\n' && --lines == 0) {
            return i + 1;
        }
    }
    return size;
}

size_t text_tail(const char *data, size_t size, size_t lines)
{
    if (lines == 0) {
        return size;
    }
    size_t end = size;
    if (end > 0 && data[end - 1] == '\n') {
        end--; /* the last line's own newline */
    }
    for (size_t i = end; i > 0; i--) {
        if (data[i - 1] == '\n' && --lines == 0) {
            return i;
        }
    }
    return 0;
}

static char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
}

bool text_contains(const char *line, size_t length, const char *pattern, bool ignore_case)
{
    size_t n = 0;
    while (pattern[n] != '\0') {
        n++;
    }
    if (n > length) {
        return false;
    }
    for (size_t start = 0; start + n <= length; start++) {
        size_t k = 0;
        while (k < n && (ignore_case ? lower(line[start + k]) == lower(pattern[k])
                                     : line[start + k] == pattern[k])) {
            k++;
        }
        if (k == n) {
            return true;
        }
    }
    return false;
}

void text_hexdump_line(char out[TEXT_HEXDUMP_LINE], uint64_t offset, const uint8_t *data,
                       size_t count)
{
    static const char hex[] = "0123456789abcdef";
    if (count > 16) {
        count = 16;
    }
    size_t n = 0;
    for (int shift = 28; shift >= 0; shift -= 4) {
        out[n++] = hex[(offset >> shift) & 15];
    }
    out[n++] = ' ';
    for (size_t i = 0; i < 16; i++) {
        out[n++] = ' ';
        if (i == 8) {
            out[n++] = ' ';
        }
        if (i < count) {
            out[n++] = hex[data[i] >> 4];
            out[n++] = hex[data[i] & 15];
        } else {
            out[n++] = ' ';
            out[n++] = ' ';
        }
    }
    out[n++] = ' ';
    out[n++] = ' ';
    out[n++] = '|';
    for (size_t i = 0; i < count; i++) {
        out[n++] = data[i] >= 0x20 && data[i] < 0x7f ? (char)data[i] : '.';
    }
    out[n++] = '|';
    out[n] = '\0';
}
