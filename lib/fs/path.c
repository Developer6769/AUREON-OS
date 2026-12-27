/*
 * lib/fs/path.c - Canonical absolute paths. See path.h.
 */
#include "lib/fs/path.h"

#include <stdbool.h>
#include <stddef.h>

/* Append the components of `path` to the canonical path in out[0 ..
 * *length). False if it does not fit. */
static bool append(const char *path, char *out, size_t size, size_t *length)
{
    size_t i = 0;
    while (path[i] != '\0') {
        while (path[i] == '/') {
            i++;
        }
        const size_t start = i;
        while (path[i] != '\0' && path[i] != '/') {
            i++;
        }
        const size_t n = i - start;
        if (n == 0 || (n == 1 && path[start] == '.')) {
            continue;
        }
        if (n == 2 && path[start] == '.' && path[start + 1] == '.') {
            while (*length > 0 && out[*length - 1] != '/') {
                (*length)--;
            }
            if (*length > 0) {
                (*length)--; /* the '/' before the removed name */
            }
            continue;
        }
        if (*length + 1 + n + 1 > size) {
            return false;
        }
        out[(*length)++] = '/';
        for (size_t k = 0; k < n; k++) {
            out[(*length)++] = path[start + k];
        }
    }
    return true;
}

bool path_resolve(const char *cwd, const char *path, char *out, size_t size)
{
    if (size < 2) {
        if (size == 1) {
            out[0] = '\0';
        }
        return false;
    }
    size_t length = 0; /* the root is kept as an empty string until the end */
    bool ok = true;
    if (path[0] != '/') {
        ok = append(cwd, out, size, &length);
    }
    ok = ok && append(path, out, size, &length);
    if (!ok) {
        out[0] = '\0';
        return false;
    }
    if (length == 0) {
        out[length++] = '/';
    }
    out[length] = '\0';
    return true;
}

bool path_within(const char *inner, const char *outer)
{
    if (outer[0] == '/' && outer[1] == '\0') {
        return true;
    }
    size_t i = 0;
    for (; outer[i] != '\0'; i++) {
        if (inner[i] != outer[i]) {
            return false;
        }
    }
    return inner[i] == '\0' || inner[i] == '/';
}
