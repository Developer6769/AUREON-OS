/*
 * lib/text/args.h - Splitting a command line into arguments.
 *
 * Arguments are separated by spaces and tabs. Double quotes group text,
 * spaces included, into one argument and are removed: `echo "a  b"c` gives
 * `echo` and `a  bc`, and `""` gives an empty argument. There is no escape
 * character.
 *
 * Pure computation with no hardware access, also compiled into the host-side
 * unit tests (tests/unit/test_args.c).
 */
#ifndef AUREON_LIB_ARGS_H
#define AUREON_LIB_ARGS_H

#include <stdbool.h>
#include <stddef.h>

enum args_result {
    ARGS_OK,
    ARGS_TOO_MANY,           /* more than max_args arguments */
    ARGS_UNTERMINATED_QUOTE, /* an opening " without its closing one */
};

/*
 * Split `line` in place: each argument is NUL-terminated inside `line`, and
 * argv[0 .. *argc - 1] point at them. On any result but ARGS_OK, *argc is 0
 * and the contents of `line` and `argv` are unspecified. `line` and `argc`
 * must not be NULL; `argv` may be NULL only if `max_args` is 0.
 */
enum args_result args_split(char *line, char **argv, size_t max_args, size_t *argc);

/* The same, also telling for each argument whether any of it was quoted
 * (quoted[i], for i < *argc; `quoted` has room for max_args). */
enum args_result args_split_quoted(char *line, char **argv, bool *quoted, size_t max_args,
                                   size_t *argc);

/* A short description of a result, for error messages. */
const char *args_result_name(enum args_result result);

#endif /* AUREON_LIB_ARGS_H */
