/*
 * lib/text/glob.c - Wildcards. See glob.h.
 *
 * Matching backtracks only to the last '*', which is enough: a later '*'
 * can absorb anything an earlier one would have, so the time is
 * O(pattern * name) at worst.
 */
#include "lib/text/glob.h"

#include <stdbool.h>
#include <stddef.h>

/* Whether `c` is in the set starting just after '['; *end gets the
 * character after its ']'. A set without ']' is no set: false, end NULL. */
static bool in_set(const char *set, char c, const char **end)
{
    const bool negate = *set == '!' || *set == '^';
    set += negate;
    bool found = false;
    bool first = true;
    for (; *set != '\0' && (first || *set != ']'); set++, first = false) {
        if (set[1] == '-' && set[2] != ']' && set[2] != '\0') {
            found |= c >= set[0] && c <= set[2];
            set += 2;
        } else {
            found |= c == *set;
        }
    }
    if (*set != ']') {
        *end = NULL;
        return false;
    }
    *end = set + 1;
    return found != negate;
}

bool glob_match(const char *pattern, const char *name)
{
    const char *star = NULL, *star_name = NULL;
    for (;;) {
        bool step = false;
        if (*pattern == '*') {
            star = ++pattern;
            star_name = name;
            continue;
        }
        if (*name != '\0') {
            if (*pattern == '?') {
                pattern++;
                step = true;
            } else if (*pattern == '[') {
                const char *end;
                const bool hit = in_set(pattern + 1, *name, &end);
                if (end == NULL) { /* a lone '[' is itself */
                    step = *name == '[';
                    pattern += step;
                } else if (hit) {
                    pattern = end;
                    step = true;
                }
            } else if (*pattern == *name) {
                pattern++;
                step = true;
            }
        }
        if (step) {
            name++;
            continue;
        }
        if (*pattern == '\0' && *name == '\0') {
            return true;
        }
        if (star == NULL || *star_name == '\0') {
            return false;
        }
        pattern = star; /* the '*' takes one character more */
        name = ++star_name;
    }
}

bool glob_has_wildcards(const char *text)
{
    for (; *text != '\0'; text++) {
        if (*text == '*' || *text == '?' || *text == '[') {
            return true;
        }
    }
    return false;
}
