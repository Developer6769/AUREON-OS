/*
 * lib/text/args.c - Splitting a command line into arguments. See args.h.
 */
#include "lib/text/args.h"

#include <stdbool.h>
#include <stddef.h>

static bool is_separator(char c)
{
    return c == ' ' || c == '\t';
}

enum args_result args_split(char *line, char **argv, size_t max_args, size_t *argc)
{
    return args_split_quoted(line, argv, NULL, max_args, argc);
}

enum args_result args_split_quoted(char *line, char **argv, bool *quoted_out, size_t max_args,
                                   size_t *argc)
{
    /*
     * `read` scans the input; `write` builds the arguments in the same
     * buffer, never ahead of `read`, because removing quotes and adding
     * terminators only shrinks the text: each argument's terminator takes
     * the place of the separator (or quote) after it, and at the very end
     * the NUL that ends `line`.
     */
    const char *read = line;
    char *write = line;
    size_t count = 0;

    *argc = 0;
    for (;;) {
        while (is_separator(*read)) {
            read++;
        }
        if (*read == '\0') {
            break;
        }
        if (count == max_args) {
            return ARGS_TOO_MANY;
        }
        if (quoted_out != NULL) {
            quoted_out[count] = false;
        }
        argv[count++] = write;

        bool quoted = false;
        while (*read != '\0' && (quoted || !is_separator(*read))) {
            if (*read == '"') {
                quoted = !quoted;
                if (quoted_out != NULL) {
                    quoted_out[count - 1] = true;
                }
            } else {
                *write++ = *read;
            }
            read++;
        }
        if (quoted) {
            return ARGS_UNTERMINATED_QUOTE;
        }
        /* Remember whether the input ended before overwriting anything:
         * `write` may now point at the NUL that `read` stopped on. */
        const bool at_end = *read == '\0';
        *write++ = '\0';
        if (at_end) {
            break;
        }
        read++; /* past the separator */
    }
    *argc = count;
    return ARGS_OK;
}

const char *args_result_name(enum args_result result)
{
    switch (result) {
    case ARGS_OK:
        return "ok";
    case ARGS_TOO_MANY:
        return "too many arguments";
    case ARGS_UNTERMINATED_QUOTE:
        return "unterminated quote";
    }
    return "unknown result";
}
