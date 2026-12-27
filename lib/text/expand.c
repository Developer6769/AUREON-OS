/*
 * lib/text/expand.c - Variables in shell lines. See expand.h.
 */
#include "lib/text/expand.h"

#include <stdbool.h>
#include <stddef.h>

static bool name_start(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static bool name_char(char c)
{
    return name_start(c) || (c >= '0' && c <= '9');
}

int expand_valid_name(const char *name, size_t length)
{
    if (length == 0 || !name_start(name[0])) {
        return 0;
    }
    for (size_t i = 1; i < length; i++) {
        if (!name_char(name[i])) {
            return 0;
        }
    }
    return 1;
}

enum expand_result expand_variables(const char *in, char *out, size_t size, expand_lookup_fn lookup,
                                    void *context)
{
    size_t o = 0;
    for (size_t i = 0; in[i] != '\0';) {
        const char *insert = NULL;
        size_t insert_length = 0;
        if (in[i] == '\\' && in[i + 1] == '$') {
            insert = "$";
            insert_length = 1;
            i += 2;
        } else if (in[i] == '$' && in[i + 1] == '{') {
            size_t end = i + 2;
            while (name_char(in[end])) {
                end++;
            }
            if (in[end] != '}' || !expand_valid_name(in + i + 2, end - i - 2)) {
                return EXPAND_BAD_BRACES;
            }
            insert = lookup(context, in + i + 2, end - i - 2);
            i = end + 1;
        } else if (in[i] == '$' && in[i + 1] == '?') { /* the last exit status */
            insert = lookup(context, "?", 1);
            i += 2;
        } else if (in[i] == '$' && name_start(in[i + 1])) {
            size_t end = i + 1;
            while (name_char(in[end])) {
                end++;
            }
            insert = lookup(context, in + i + 1, end - i - 1);
            i = end;
        } else {
            insert = in + i;
            insert_length = 1;
            i++;
        }
        if (insert != NULL && insert_length == 0) {
            while (insert[insert_length] != '\0') {
                insert_length++;
            }
        }
        for (size_t k = 0; k < insert_length; k++) {
            if (o + 1 >= size) {
                return EXPAND_TOO_LONG;
            }
            out[o++] = insert[k];
        }
    }
    if (o >= size) {
        return EXPAND_TOO_LONG;
    }
    out[o] = '\0';
    return EXPAND_OK;
}
