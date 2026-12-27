/*
 * lib/fs/path.h - Turning a path typed by a user into a canonical absolute one.
 *
 * A canonical path starts with '/', has no empty, "." or ".." components
 * and no trailing '/': "/", "/docs", "/disk/notes/a.txt". ".." at the root
 * stays at the root.
 *
 * Pure computation, also compiled into the host-side unit tests
 * (tests/unit/test_path.c).
 */
#ifndef AUREON_LIB_PATH_H
#define AUREON_LIB_PATH_H

#include <stdbool.h>
#include <stddef.h>

#define PATH_MAX_LENGTH 255

/*
 * Resolve `path` against the canonical directory `cwd` (ignored when `path`
 * starts with '/') into `out` (`size` bytes). False, with `out` empty, if
 * the result would not fit.
 */
bool path_resolve(const char *cwd, const char *path, char *out, size_t size);

/* Whether canonical path `inner` is `outer` or inside it: "/a/b" is inside
 * "/a" and "/", not inside "/ab". */
bool path_within(const char *inner, const char *outer);

#endif /* AUREON_LIB_PATH_H */
