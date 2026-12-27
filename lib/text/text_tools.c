/*
 * lib/text/text_tools.c - Text command computations. See text_tools.h.
 */
#include "lib/text/text_tools.h"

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

size_t text_split_lines(const char *data, size_t size, struct text_line *lines, size_t max)
{
    size_t count = 0;
    for (size_t start = 0; start < size;) {
        size_t end = start;
        while (end < size && data[end] != '\n') {
            end++;
        }
        if (count < max) {
            lines[count] = (struct text_line){data + start, end - start};
        }
        count++;
        start = end + 1;
    }
    return count;
}

static char fold(char c, bool ignore_case)
{
    return ignore_case && c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
}

static int compare_text(struct text_line a, struct text_line b, bool ignore_case)
{
    const size_t n = a.length < b.length ? a.length : b.length;
    for (size_t i = 0; i < n; i++) {
        const unsigned char x = (unsigned char)fold(a.start[i], ignore_case);
        const unsigned char y = (unsigned char)fold(b.start[i], ignore_case);
        if (x != y) {
            return x < y ? -1 : 1;
        }
    }
    return a.length < b.length ? -1 : a.length > b.length ? 1 : 0;
}

/* The integer a line starts with (after spaces), as sort -n reads it: a
 * line without one counts as 0. Saturates rather than overflowing. */
static int64_t leading_number(struct text_line line)
{
    size_t i = 0;
    while (i < line.length && (line.start[i] == ' ' || line.start[i] == '\t')) {
        i++;
    }
    const bool negative = i < line.length && line.start[i] == '-';
    i += negative;
    int64_t value = 0;
    for (; i < line.length && line.start[i] >= '0' && line.start[i] <= '9'; i++) {
        const int digit = line.start[i] - '0';
        value = value > (INT64_MAX - digit) / 10 ? INT64_MAX : value * 10 + digit;
    }
    return negative ? -value : value;
}

static int compare_lines(struct text_line a, struct text_line b, unsigned int flags)
{
    int order = 0;
    if ((flags & TEXT_SORT_NUMERIC) != 0) {
        const int64_t x = leading_number(a), y = leading_number(b);
        order = x < y ? -1 : x > y ? 1 : 0;
    }
    if (order == 0) {
        order = compare_text(a, b, (flags & TEXT_SORT_FOLD) != 0);
    }
    return (flags & TEXT_SORT_REVERSE) != 0 ? -order : order;
}

void text_sort_lines(struct text_line *lines, size_t count, struct text_line *scratch,
                     unsigned int flags)
{
    /* Bottom-up merge sort: stable, and O(n log n) whatever the input. */
    struct text_line *from = lines, *to = scratch;
    for (size_t width = 1; width < count; width *= 2) {
        for (size_t left = 0; left < count; left += 2 * width) {
            const size_t middle = left + width < count ? left + width : count;
            const size_t right = middle + width < count ? middle + width : count;
            size_t i = left, j = middle, k = left;
            while (i < middle && j < right) {
                to[k++] = compare_lines(from[j], from[i], flags) < 0 ? from[j++] : from[i++];
            }
            while (i < middle) {
                to[k++] = from[i++];
            }
            while (j < right) {
                to[k++] = from[j++];
            }
        }
        struct text_line *swap = from;
        from = to;
        to = swap;
    }
    if (from != lines) {
        for (size_t i = 0; i < count; i++) {
            lines[i] = from[i];
        }
    }
}

bool text_lines_equal(struct text_line a, struct text_line b, bool ignore_case)
{
    return compare_text(a, b, ignore_case) == 0;
}
