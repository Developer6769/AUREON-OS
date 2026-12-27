/*
 * tests/unit/test_args.c - Host tests for lib/text/args.c.
 */
#include "lib/text/args.h"
#include "unit_test.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#define MAX_ARGS 8

/*
 * Split a heap copy of `input` (so ASan catches any access past its end)
 * and compare with `expected`, `expected_count` strings.
 */
static void check_split(const char *input, enum args_result expected_result,
                        const char *const *expected, size_t expected_count)
{
    const size_t size = strlen(input) + 1;
    char *line = malloc(size);
    memcpy(line, input, size);
    char *argv[MAX_ARGS];
    size_t argc = 99;

    const enum args_result result = args_split(line, argv, MAX_ARGS, &argc);
    CHECK_EQ(result, expected_result);
    if (result != ARGS_OK) {
        CHECK_EQ(argc, 0);
        free(line);
        return;
    }
    CHECK_EQ(argc, expected_count);
    for (size_t i = 0; i < argc && i < expected_count; i++) {
        if (strcmp(argv[i], expected[i]) != 0) {
            fprintf(stderr, "    input \"%s\": argument %zu is \"%s\", expected \"%s\"\n", input, i,
                    argv[i], expected[i]);
        }
        CHECK_EQ(strcmp(argv[i], expected[i]), 0);
        /* Every argument lies inside the line buffer. */
        CHECK_EQ(argv[i] >= line && argv[i] + strlen(argv[i]) < line + size, true);
    }
    free(line);
}

#define SPLIT(input, ...)                                                                          \
    do {                                                                                           \
        static const char *const expected_[] = {__VA_ARGS__};                                      \
        check_split((input), ARGS_OK, expected_, sizeof expected_ / sizeof expected_[0]);          \
    } while (0)

#define SPLIT_NONE(input) check_split((input), ARGS_OK, NULL, 0)

#define SPLIT_FAILS(input, result) check_split((input), (result), NULL, 0)

static void test_empty_and_blank(void)
{
    SPLIT_NONE("");
    SPLIT_NONE(" ");
    SPLIT_NONE(" \t  \t");
}

static void test_words(void)
{
    SPLIT("help", "help");
    SPLIT("echo hello world", "echo", "hello", "world");
    SPLIT("  echo   hello\tworld  ", "echo", "hello", "world");
    SPLIT("a b c d e f g h", "a", "b", "c", "d", "e", "f", "g", "h");
}

static void test_quotes(void)
{
    SPLIT("echo \"hello  world\"", "echo", "hello  world");
    SPLIT("echo \"a b\"c d", "echo", "a bc", "d");
    SPLIT("echo x\"y z\"", "echo", "xy z");
    SPLIT("echo \"\"", "echo", "");
    SPLIT("\"\" \"\"", "", "");
    SPLIT("\"\t\"", "\t");
    SPLIT("a\"\"b", "ab");
    SPLIT("\"one\"\"two\"", "onetwo");
}

static void test_errors(void)
{
    SPLIT_FAILS("echo \"hello", ARGS_UNTERMINATED_QUOTE);
    SPLIT_FAILS("\"", ARGS_UNTERMINATED_QUOTE);
    SPLIT_FAILS("a \"b\" \"c", ARGS_UNTERMINATED_QUOTE);
    SPLIT_FAILS("a b c d e f g h i", ARGS_TOO_MANY);
}

static void test_no_room(void)
{
    char line[] = "x";
    size_t argc = 5;
    CHECK_EQ(args_split(line, NULL, 0, &argc), ARGS_TOO_MANY);
    CHECK_EQ(argc, 0);
    char blank[] = "   ";
    CHECK_EQ(args_split(blank, NULL, 0, &argc), ARGS_OK);
    CHECK_EQ(argc, 0);
}

static void test_names(void)
{
    CHECK_EQ(strcmp(args_result_name(ARGS_OK), "ok"), 0);
    CHECK_EQ(strcmp(args_result_name(ARGS_TOO_MANY), "too many arguments"), 0);
    CHECK_EQ(strcmp(args_result_name(ARGS_UNTERMINATED_QUOTE), "unterminated quote"), 0);
}

static void test_quoted(void)
{
    char line[] = "find \"*.txt\" a\"b c\"d *.c \"\"";
    char *argv[8];
    bool quoted[8];
    size_t argc;
    CHECK_EQ(args_split_quoted(line, argv, quoted, 8, &argc), ARGS_OK);
    CHECK_EQ(argc, 5);
    CHECK_EQ(strcmp(argv[1], "*.txt"), 0);
    CHECK_EQ(quoted[0], false);
    CHECK_EQ(quoted[1], true);
    CHECK_EQ(strcmp(argv[2], "ab cd"), 0);
    CHECK_EQ(quoted[2], true);
    CHECK_EQ(quoted[3], false);
    CHECK_EQ(strcmp(argv[4], ""), 0);
    CHECK_EQ(quoted[4], true);
}

int main(void)
{
    test_empty_and_blank();
    test_words();
    test_quotes();
    test_errors();
    test_no_room();
    test_names();
    test_quoted();
    UNIT_TEST_MAIN_END("args");
}
