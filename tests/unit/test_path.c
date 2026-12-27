/*
 * tests/unit/test_path.c - Host tests for lib/fs/path.c.
 */
#include "lib/fs/path.h"

#include "unit_test.h"

#include <string.h>

static bool resolves(const char *cwd, const char *path, const char *expected)
{
    char out[64];
    const bool ok = path_resolve(cwd, path, out, sizeof out);
    const bool same = ok && strcmp(out, expected) == 0;
    if (!same) {
        fprintf(stderr, "    \"%s\" from \"%s\" gave \"%s\", expected \"%s\"\n", path, cwd, out,
                expected);
    }
    return same;
}

int main(void)
{
    CHECK_EQ(resolves("/", "", "/"), true);
    CHECK_EQ(resolves("/", ".", "/"), true);
    CHECK_EQ(resolves("/", "..", "/"), true);
    CHECK_EQ(resolves("/", "../../a", "/a"), true);
    CHECK_EQ(resolves("/", "docs", "/docs"), true);
    CHECK_EQ(resolves("/docs", "notes/", "/docs/notes"), true);
    CHECK_EQ(resolves("/docs", "/tmp//x/./y/..", "/tmp/x"), true);
    CHECK_EQ(resolves("/a/b/c", "..", "/a/b"), true);
    CHECK_EQ(resolves("/a/b/c", "../../..", "/"), true);
    CHECK_EQ(resolves("/a", "..x/.y", "/a/..x/.y"), true);
    CHECK_EQ(resolves("/disk", "Long Name.txt", "/disk/Long Name.txt"), true);

    /* Too long: refused, with an empty result. */
    char small[8];
    CHECK_EQ(path_resolve("/", "abcdef", small, sizeof small), true);
    CHECK_EQ(strcmp(small, "/abcdef"), 0);
    CHECK_EQ(path_resolve("/", "abcdefg", small, sizeof small), false);
    CHECK_EQ(small[0], '\0');
    CHECK_EQ(path_resolve("/abcdef", "x", small, sizeof small), false);
    /* A long detour that ends short is fine. */
    CHECK_EQ(path_resolve("/", "abc/../de", small, sizeof small), true);
    CHECK_EQ(strcmp(small, "/de"), 0);
    char one[1];
    CHECK_EQ(path_resolve("/", "", one, sizeof one), false);

    CHECK_EQ(path_within("/a/b", "/a"), true);
    CHECK_EQ(path_within("/a", "/a"), true);
    CHECK_EQ(path_within("/a", "/"), true);
    CHECK_EQ(path_within("/", "/"), true);
    CHECK_EQ(path_within("/ab", "/a"), false);
    CHECK_EQ(path_within("/a", "/a/b"), false);
    CHECK_EQ(path_within("/", "/a"), false);
    UNIT_TEST_MAIN_END("path");
}
