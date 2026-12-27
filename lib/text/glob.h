/*
 * lib/text/glob.h - Shell wildcards: '*' any run of characters, '?' any one,
 * "[abc]", "[a-z]" and "[!abc]" one from (or not from) a set.
 *
 * Pure computation, also compiled into the host-side unit tests
 * (tests/unit/test_glob.c).
 */
#ifndef AUREON_LIB_GLOB_H
#define AUREON_LIB_GLOB_H

#include <stdbool.h>

/* Whether `name` matches `pattern` as a whole. */
bool glob_match(const char *pattern, const char *name);

/* Whether `text` has any wildcard characters. */
bool glob_has_wildcards(const char *text);

#endif /* AUREON_LIB_GLOB_H */
