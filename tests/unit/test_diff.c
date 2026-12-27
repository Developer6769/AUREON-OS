/*
 * tests/unit/test_diff.c - Host tests for lib/text/diff.c.
 */
#include "lib/text/diff.h"

#include "unit_test.h"

#include <stdlib.h>
#include <string.h>

/* The script as "=a -b +c" for one-letter lines. */
static const char *script(const char *a, const char *b)
{
    static char out[128];
    struct text_line la[16], lb[16];
    const size_t n = strlen(a), m = strlen(b);
    for (size_t i = 0; i < n; i++) {
        la[i] = (struct text_line){a + i, 1};
    }
    for (size_t i = 0; i < m; i++) {
        lb[i] = (struct text_line){b + i, 1};
    }
    void *work = malloc(diff_work_size(n, m));
    struct diff_step steps[32];
    const size_t count = diff_lines(la, n, lb, m, work, steps);
    free(work);
    size_t o = 0;
    for (size_t i = 0; i < count; i++) {
        const struct diff_step s = steps[i];
        out[o++] = s.kind == DIFF_SAME ? '=' : s.kind == DIFF_REMOVED ? '-' : '+';
        out[o++] = s.kind == DIFF_ADDED ? b[s.b] : a[s.a];
    }
    out[o] = '\0';
    return out;
}

static size_t changes(const char *a, const char *b)
{
    const char *s = script(a, b);
    size_t n = 0;
    for (; *s != '\0'; s += 2) {
        n += *s != '=';
    }
    return n;
}

int main(void)
{
    CHECK_EQ(strcmp(script("", ""), ""), 0);
    CHECK_EQ(strcmp(script("abc", "abc"), "=a=b=c"), 0);
    CHECK_EQ(strcmp(script("abc", ""), "-a-b-c"), 0);
    CHECK_EQ(strcmp(script("", "xy"), "+x+y"), 0);
    CHECK_EQ(strcmp(script("abc", "abxc"), "=a=b+x=c"), 0);
    CHECK_EQ(strcmp(script("abxc", "abc"), "=a=b-x=c"), 0);
    CHECK_EQ(strcmp(script("abc", "aXc"), "=a-b+X=c"), 0);
    /* Shortest: ABCABBA to CBABAC is 5 changes (the LCS has 4 lines). */
    CHECK_EQ(changes("ABCABBA", "CBABAC"), 5);
    CHECK_EQ(changes("abcdef", "fedcba"), 10);
    CHECK_EQ(changes("same", "same"), 0);

    /* Whole lines are compared, not their first letters. */
    struct text_line a[2] = {{"one", 3}, {"two", 3}}, b[2] = {{"one", 3}, {"twins", 5}};
    void *work = malloc(diff_work_size(2, 2));
    struct diff_step steps[4];
    CHECK_EQ(diff_lines(a, 2, b, 2, work, steps), 3);
    free(work);
    CHECK_EQ(steps[0].kind, DIFF_SAME);
    CHECK_EQ(steps[1].kind, DIFF_REMOVED);
    CHECK_EQ(steps[1].a, 1);
    CHECK_EQ(steps[2].kind, DIFF_ADDED);
    CHECK_EQ(steps[2].b, 1);
    UNIT_TEST_MAIN_END("diff");
}
