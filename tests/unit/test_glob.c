/*
 * tests/unit/test_glob.c - Host tests for lib/text/glob.c.
 */
#include "lib/text/glob.h"

#include "unit_test.h"

int main(void)
{
    CHECK_EQ(glob_match("", ""), true);
    CHECK_EQ(glob_match("", "a"), false);
    CHECK_EQ(glob_match("abc", "abc"), true);
    CHECK_EQ(glob_match("abc", "abd"), false);
    CHECK_EQ(glob_match("abc", "ab"), false);
    CHECK_EQ(glob_match("*", ""), true);
    CHECK_EQ(glob_match("*", "anything"), true);
    CHECK_EQ(glob_match("*.txt", "notes.txt"), true);
    CHECK_EQ(glob_match("*.txt", "notes.txt.bak"), false);
    CHECK_EQ(glob_match("*.txt", ".txt"), true);
    CHECK_EQ(glob_match("a*b*c", "aXXbYYc"), true);
    CHECK_EQ(glob_match("a*b*c", "abc"), true);
    CHECK_EQ(glob_match("a*b*c", "acb"), false);
    CHECK_EQ(glob_match("*a*a*a*", "banana"), true);
    CHECK_EQ(glob_match("*a*a*a*a*", "banana"), false);
    CHECK_EQ(glob_match("**x", "abx"), true);
    CHECK_EQ(glob_match("?", "a"), true);
    CHECK_EQ(glob_match("?", ""), false);
    CHECK_EQ(glob_match("??.c", "ab.c"), true);
    CHECK_EQ(glob_match("??.c", "a.c"), false);
    CHECK_EQ(glob_match("[abc]x", "bx"), true);
    CHECK_EQ(glob_match("[abc]x", "dx"), false);
    CHECK_EQ(glob_match("[a-c]", "b"), true);
    CHECK_EQ(glob_match("[a-c]", "d"), false);
    CHECK_EQ(glob_match("[!a-c]", "d"), true);
    CHECK_EQ(glob_match("[!a-c]", "a"), false);
    CHECK_EQ(glob_match("[]]", "]"), true);  /* ']' first is a member */
    CHECK_EQ(glob_match("[a-]", "-"), true); /* '-' last is a member */
    CHECK_EQ(glob_match("[0-9][0-9]", "42"), true);
    CHECK_EQ(glob_match("file[", "file["), true); /* no ']': a plain '[' */
    CHECK_EQ(glob_match("file[", "filex"), false);
    CHECK_EQ(glob_match("*[0-9]", "track7"), true);
    CHECK_EQ(glob_match("*[0-9]", "track"), false);
    CHECK_EQ(glob_match("Meeting*2026.txt", "Meeting-Notes-2026.txt"), true);
    /* Many stars against a long miss: stays fast. */
    CHECK_EQ(glob_match("*a*a*a*a*a*a*a*a*b", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"),
             false);

    CHECK_EQ(glob_has_wildcards("plain.txt"), false);
    CHECK_EQ(glob_has_wildcards("*.txt"), true);
    CHECK_EQ(glob_has_wildcards("a?"), true);
    CHECK_EQ(glob_has_wildcards("[ab]"), true);
    UNIT_TEST_MAIN_END("glob");
}
