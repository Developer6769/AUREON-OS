/*
 * kernel/cmdline.c - Kernel command line parsing. See cmdline.h.
 */
#include "kernel/cmdline.h"

#include <stdbool.h>
#include <stddef.h>

/* Length of `s`, examining at most `limit` bytes. */
static size_t bounded_length(const char *s, size_t limit)
{
    size_t length = 0;
    while (length < limit && s[length] != '\0') {
        length++;
    }
    return length;
}

static bool is_valid_key(const char *key, size_t key_length)
{
    if (key_length == 0) {
        return false;
    }
    for (size_t i = 0; i < key_length; i++) {
        if (key[i] == ' ' || key[i] == '=') {
            return false;
        }
    }
    return true;
}

static bool bytes_equal(const char *a, const char *b, size_t length)
{
    for (size_t i = 0; i < length; i++) {
        if (a[i] != b[i]) {
            return false;
        }
    }
    return true;
}

bool cmdline_find(const char *cmdline, const char *key, const char **value, size_t *value_length)
{
    if (cmdline == NULL || key == NULL) {
        return false;
    }
    const size_t key_length = bounded_length(key, CMDLINE_MAX_LENGTH);
    if (!is_valid_key(key, key_length)) {
        return false;
    }

    const size_t length = bounded_length(cmdline, CMDLINE_MAX_LENGTH);
    size_t position = 0;

    while (position < length) {
        /* Skip the spaces between options. */
        while (position < length && cmdline[position] == ' ') {
            position++;
        }
        const size_t option_start = position;
        while (position < length && cmdline[position] != ' ') {
            position++;
        }
        const size_t option_length = position - option_start;
        const char *option = cmdline + option_start;

        /* The option's key is everything up to its first '='. */
        size_t name_length = 0;
        while (name_length < option_length && option[name_length] != '=') {
            name_length++;
        }

        if (name_length == key_length && bytes_equal(option, key, key_length)) {
            const bool has_value = name_length < option_length;
            const size_t value_start = has_value ? name_length + 1 : name_length;
            if (value != NULL) {
                *value = option + value_start;
            }
            if (value_length != NULL) {
                *value_length = option_length - value_start;
            }
            return true;
        }
    }
    return false;
}

bool cmdline_value_equals(const char *cmdline, const char *key, const char *expected)
{
    const char *value;
    size_t value_length;

    if (expected == NULL || !cmdline_find(cmdline, key, &value, &value_length)) {
        return false;
    }
    const size_t expected_length = bounded_length(expected, CMDLINE_MAX_LENGTH);
    return value_length == expected_length && bytes_equal(value, expected, value_length);
}
