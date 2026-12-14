/*
 * kernel/cmdline.h - Kernel command line parsing.
 *
 * The command line is a string from the bootloader configuration (the
 * `cmdline:` option in limine.conf), for example:
 *
 *     selftest=fault-ud verbose
 *
 * It is a space-separated list of options, each either `key=value` or a bare
 * `key`. The string comes from outside the kernel, so every function here
 * treats it as untrusted: scanning stops at CMDLINE_MAX_LENGTH bytes even if
 * no NUL terminator was found, and nothing is ever written to it.
 *
 * Pure functions with no hardware access, also compiled into the host-side
 * unit tests (tests/unit/test_cmdline.c).
 */
#ifndef AUREON_KERNEL_CMDLINE_H
#define AUREON_KERNEL_CMDLINE_H

#include <stdbool.h>
#include <stddef.h>

/* Bytes of command line examined at most; anything beyond is ignored. */
#define CMDLINE_MAX_LENGTH 4096

/*
 * Find option `key` in `cmdline`. On success, return true and point `*value`
 * at the start of its value inside `cmdline` (not NUL-terminated) and set
 * `*value_length`. A bare `key` with no `=` has an empty value. If the key
 * appears more than once, the first occurrence wins.
 *
 * Returns false if `cmdline` or `key` is NULL, `key` is empty or contains a
 * space or '=', or the key is not present. `value` and `value_length` may be
 * NULL when only presence matters.
 */
bool cmdline_find(const char *cmdline, const char *key, const char **value, size_t *value_length);

/* True if option `key` is present with exactly the value `expected`. */
bool cmdline_value_equals(const char *cmdline, const char *key, const char *expected);

#endif /* AUREON_KERNEL_CMDLINE_H */
