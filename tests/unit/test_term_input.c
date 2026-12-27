/*
 * tests/unit/test_term_input.c - Host tests for lib/text/term_input.c.
 */
#include "lib/text/term_input.h"

#include "lib/text/key_codes.h"
#include "unit_test.h"

#include <string.h>

/* The keys `bytes` give, as a string (key codes as their byte values). */
static const char *keys(const char *bytes, bool idle_at_end)
{
    static char out[64];
    struct term_input input;
    term_input_init(&input);
    size_t n = 0;
    for (const char *b = bytes; *b != '\0'; b++) {
        char key;
        if (term_input_feed(&input, (uint8_t)*b, &key)) {
            out[n++] = key;
        }
        if (term_input_take(&input, &key)) {
            out[n++] = key;
        }
    }
    char key;
    if (idle_at_end && term_input_idle(&input, &key)) {
        out[n++] = key;
    }
    out[n] = '\0';
    return out;
}

static bool gives(const char *bytes, const char *expected, bool idle_at_end)
{
    const char *got = keys(bytes, idle_at_end);
    if (strcmp(got, expected) != 0) {
        fprintf(stderr, "    keys differ for a test input (%zu vs %zu keys)\n", strlen(got),
                strlen(expected));
        return false;
    }
    return true;
}

int main(void)
{
    CHECK_EQ(gives("ls\r", "ls\n", false), true);
    CHECK_EQ(gives("ls\r\n", "ls\n", false), true);
    CHECK_EQ(gives("ls\n", "ls\n", false), true);
    CHECK_EQ(gives("a\r\rb\n\n", "a\n\nb\n\n", false), true);
    CHECK_EQ(gives("ab\x7f\b", "ab\b\b", false), true);
    const char arrows[] = {(char)KEY_CODE_UP, (char)KEY_CODE_DOWN, (char)KEY_CODE_RIGHT,
                           (char)KEY_CODE_LEFT, 0};
    CHECK_EQ(gives("\x1b[A\x1b[B\x1b[C\x1b[D", arrows, false), true);
    CHECK_EQ(gives("\x1bOA\x1bOB\x1bOC\x1bOD", arrows, false), true);
    const char editing[] = {(char)KEY_CODE_HOME,      (char)KEY_CODE_END,
                            (char)KEY_CODE_DELETE,    (char)KEY_CODE_PAGE_UP,
                            (char)KEY_CODE_PAGE_DOWN, (char)KEY_CODE_HOME,
                            (char)KEY_CODE_END,       0};
    CHECK_EQ(gives("\x1b[H\x1b[F\x1b[3~\x1b[5~\x1b[6~\x1b[1~\x1b[4~", editing, false), true);
    /* Modifiers and unknown keys give nothing; what follows is kept. */
    const char right[] = {(char)KEY_CODE_RIGHT, 'x', 0};
    CHECK_EQ(gives("\x1b[1;5C"
                   "x",
                   right, false),
             true);
    CHECK_EQ(gives("\x1b[2~\x1b[15~\x1b[Zy", "y", false), true);
    /* A lone ESC: when idle, or when a plain byte follows it. */
    CHECK_EQ(gives("\x1b", "\x1b", true), true);
    CHECK_EQ(gives("\x1b", "", false), true);
    CHECK_EQ(gives("\x1bq", "\x1bq", false), true);
    CHECK_EQ(gives("\x1b\x1b", "\x1b\x1b", true), true);
    CHECK_EQ(gives("\x1b\r", "\x1b\n", false), true);
    /* Bytes above ASCII give nothing. */
    CHECK_EQ(gives("a\xc3\xa9z", "az", false), true);
    UNIT_TEST_MAIN_END("term_input");
}
