/*
 * lib/text/expand.h - Put variables' values into a shell line: $NAME and
 * ${NAME}, where a name is a letter or '_' then letters, digits or '_'.
 * A '$' before anything else stays as it is; "\$" is a plain '$'.
 *
 * Pure computation, also compiled into the host-side unit tests
 * (tests/unit/test_expand.c).
 */
#ifndef AUREON_LIB_EXPAND_H
#define AUREON_LIB_EXPAND_H

#include <stddef.h>

/* A variable's value, or NULL if it has none (it expands to nothing). */
typedef const char *(*expand_lookup_fn)(void *context, const char *name, size_t length);

enum expand_result {
    EXPAND_OK,
    EXPAND_TOO_LONG,   /* the result did not fit in `size` bytes */
    EXPAND_BAD_BRACES, /* "${" without a name and "}" */
};

/* `in` with its variables replaced, into out[0 .. size). */
enum expand_result expand_variables(const char *in, char *out, size_t size, expand_lookup_fn lookup,
                                    void *context);

/* Whether name[0 .. length) is a valid variable name. */
int expand_valid_name(const char *name, size_t length);

#endif /* AUREON_LIB_EXPAND_H */
