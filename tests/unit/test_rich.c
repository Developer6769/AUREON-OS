/*
 * tests/unit/test_rich.c - Host tests for lib/office/rich.c.
 */
#include "lib/office/rich.h"

#include "unit_test.h"

#include <stdlib.h>
#include <string.h>

static struct rich a, b;
static char out[16 * RICH_MAX];

static void read_text(struct rich *r, const char *text)
{
    CHECK_EQ(rich_read(r, text, strlen(text)) == NULL, true);
}

static bool refused(const char *text)
{
    return rich_read(&a, text, strlen(text)) != NULL && a.size == 1;
}

static bool shows(const struct rich *r, const char *text)
{
    return r->size == strlen(text) && memcmp(r->text, text, r->size) == 0;
}

static bool writes(const struct rich *r, const char *text)
{
    const size_t size = rich_write(r, out, sizeof out);
    return size == strlen(text) && memcmp(out, text, size) == 0;
}

/* What is written is read as the same text, and written the same again. */
static void check_round(const char *name)
{
    static char again[sizeof out];
    const size_t size = rich_write(&a, out, sizeof out);
    CHECK_EQ(rich_read(&b, out, size) == NULL, true);
    if (b.size != a.size || memcmp(a.text, b.text, a.size) != 0) {
        fprintf(stderr, "%s: not the same text: [%.*s]\n", name, (int)size, out);
        CHECK_EQ(0, 1);
    }
    for (size_t i = 0; i < a.size; i++) {
        if (a.text[i] != ' ' && a.look[i] != b.look[i]) { /* a space's look may go */
            fprintf(stderr, "%s: not the same look: [%.*s]\n", name, (int)size, out);
            CHECK_EQ(a.look[i], b.look[i]);
        }
    }
    CHECK_EQ(rich_write(&b, again, sizeof again), size);
    CHECK_EQ(memcmp(out, again, size), 0);
}

static int one(char c, unsigned int look, enum rich_kind kind, int size)
{
    (void)c, (void)look, (void)kind;
    return size;
}

static void type(const char *text)
{
    rich_begin(&a);
    CHECK_EQ(rich_put(&a, a.cursor, a.cursor, text, NULL, strlen(text), 0), true);
}

int main(void)
{
    /* Reading. */
    read_text(&a, "");
    CHECK_EQ(shows(&a, "\n"), true);
    CHECK_EQ(writes(&a, ""), true);
    read_text(&a,
              "# Title\nsome **bold** and\n*slanted* <u>text</u>\n\n- one\n- two\n\n7. x\n8) y\n");
    CHECK_EQ(shows(&a, "Title\nsome bold and slanted text\none\ntwo\nx\ny\n"), true);
    CHECK_EQ(rich_kind(&a, 0), RICH_H1);
    CHECK_EQ(rich_kind(&a, 6), RICH_PLAIN);
    CHECK_EQ(rich_kind(&a, a.size - 1), RICH_NUMBER);
    CHECK_EQ(a.look[11], RICH_BOLD);
    CHECK_EQ(a.look[14], RICH_BOLD);
    CHECK_EQ(a.look[15], 0);
    CHECK_EQ(a.look[20], RICH_ITALIC);
    CHECK_EQ(a.look[28], RICH_UNDERLINE);
    CHECK_EQ(writes(&a, "# Title\n\nsome **bold** and *slanted* <u>text</u>\n\n- one\n- two\n\n"
                        "1. x\n2. y\n"),
             true);
    check_round("simple");
    read_text(&a, "2 * 3 * 4, 5*3 and a ** b, <u>, \\*x\\*\nborn in\n1984. Good  \nbreak");
    CHECK_EQ(shows(&a, "2 * 3 * 4, 5*3 and a ** b, <u>, *x* born in 1984. Good\nbreak\n"), true);
    for (size_t i = 0; i < a.size; i++) {
        CHECK_EQ(a.look[i], 0);
    }
    check_round("stars");

    /* What would be lost. */
    CHECK_EQ(refused("```\ncode\n```"), true);
    CHECK_EQ(refused("a `b` c"), true);
    CHECK_EQ(refused("| a | b |"), true);
    CHECK_EQ(refused("> quote"), true);
    CHECK_EQ(refused("- a\n  - b"), true);
    CHECK_EQ(refused("#### deep"), true);
    CHECK_EQ(refused("    code"), true);
    CHECK_EQ(refused("Title\n====="), true);
    CHECK_EQ(refused("a\n\n***\n\nb"), true);

    /* Changes, and back. */
    read_text(&a, "");
    type("Hello");
    rich_begin(&a);
    rich_set_kind(&a, 0, 0, RICH_H1);
    rich_begin(&a);
    CHECK_EQ(rich_enter(&a), true);
    type("one\ntwo");
    CHECK_EQ(writes(&a, "# Hello\n\none\n\ntwo\n"), true);
    rich_begin(&a);
    rich_toggle(&a, 2, 8, RICH_BOLD);
    CHECK_EQ(writes(&a, "# He**llo**\n\n**on**e\n\ntwo\n"), true);
    rich_toggle(&a, 2, 8, RICH_BOLD);
    CHECK_EQ(writes(&a, "# Hello\n\none\n\ntwo\n"), true);
    rich_begin(&a);
    CHECK_EQ(rich_put(&a, 3, 11, "", NULL, 0, 0), true); /* stays a heading */
    CHECK_EQ(writes(&a, "# Helwo\n"), true);
    CHECK_EQ(rich_undo(&a), true);
    CHECK_EQ(writes(&a, "# Hello\n\none\n\ntwo\n"), true);
    CHECK_EQ(rich_redo(&a), true);
    CHECK_EQ(writes(&a, "# Helwo\n"), true);
    while (rich_undo(&a)) {
    }
    CHECK_EQ(shows(&a, "\n"), true);
    CHECK_EQ(a.look[0], RICH_PLAIN);
    while (rich_redo(&a)) {
    }
    CHECK_EQ(writes(&a, "# Helwo\n"), true);
    CHECK_EQ(rich_splice(&a, 0, a.size, "x", a.look, 1), false); /* its end would be gone */
    CHECK_EQ(rich_splice(&a, 0, a.size, "", a.look, 0), false);

    /* Enter in a list, and in an empty line of it. */
    read_text(&a, "- a");
    a.cursor = 1;
    CHECK_EQ(rich_enter(&a), true);
    CHECK_EQ(writes(&a, "- a\n- \n"), true);
    check_round("empty item");
    CHECK_EQ(rich_enter(&a), true);
    CHECK_EQ(writes(&a, "- a\n\n<br>\n"), true);
    check_round("empty line");

    /* Rows and words. */
    read_text(&a, "the quick brownfox\n\nend");
    CHECK_EQ(rich_row(&a, 0, 9, one, 1), 4 + 6);
    CHECK_EQ(rich_row(&a, 10, 5, one, 1), 15); /* a word wider than the row */
    CHECK_EQ(rich_row(&a, 15, 5, one, 1), 19);
    CHECK_EQ(rich_row(&a, 19, 0, one, 1), 20); /* at least one character */
    CHECK_EQ(rich_find(&a, 0, "QUICK"), 4);
    CHECK_EQ(rich_find(&a, 10, "the"), 0);
    CHECK_EQ(rich_find(&a, 0, "slow"), a.size);

    /* Any text comes back from its file; and any change can be taken back. */
    static const char letters[] = "ab *\\`<u>/br&#32;-+.1)|>~=\n\n  ";
    srand(1);
    for (int round = 0; round < 20000; round++) {
        read_text(&a, "");
        const int changes = 1 + rand() % 12;
        for (int i = 0; i < changes; i++) {
            char text[12];
            size_t n = (size_t)rand() % sizeof text;
            for (size_t k = 0; k < n; k++) {
                text[k] = letters[(size_t)rand() % (sizeof letters - 1)];
            }
            const size_t x = (size_t)rand() % a.size, y = (size_t)rand() % a.size;
            const size_t from = x < y ? x : y, to = x < y ? y : x;
            rich_begin(&a);
            switch (rand() % 4) {
            case 0:
                rich_toggle(&a, from, to, 1u << rand() % 3);
                break;
            case 1:
                rich_set_kind(&a, from, to, (enum rich_kind)(rand() % 6));
                break;
            case 2:
                a.cursor = from;
                CHECK_EQ(rich_enter(&a), true);
                break;
            default:
                CHECK_EQ(rich_put(&a, from, to, text, NULL, n, (unsigned int)rand() % 8), true);
            }
            CHECK_EQ(a.text[a.size - 1], '\n');
        }
        check_round("random");
        const size_t size = rich_write(&a, out, sizeof out);
        char *kept = malloc(size + 1);
        memcpy(kept, out, size);
        while (rich_undo(&a)) {
        }
        CHECK_EQ(shows(&a, "\n"), true);
        while (rich_redo(&a)) {
        }
        CHECK_EQ(rich_write(&a, out, sizeof out), size);
        CHECK_EQ(memcmp(kept, out, size), 0);
        free(kept);
    }
    /* Random files: read or refused, never more than there is room for. */
    for (int round = 0; round < 20000; round++) {
        char text[64];
        const size_t n = (size_t)rand() % sizeof text;
        for (size_t k = 0; k < n; k++) {
            text[k] = letters[(size_t)rand() % (sizeof letters - 1)];
        }
        if (rich_read(&a, text, n) == NULL) {
            check_round("random file");
        }
    }

    /* The most there is room for. */
    char *large = malloc(RICH_MAX + 1);
    memset(large, 'x', RICH_MAX + 1);
    CHECK_EQ(rich_read(&a, large, RICH_MAX) != NULL, true);
    CHECK_EQ(rich_read(&a, large, RICH_MAX - 1) == NULL, true);
    CHECK_EQ(a.size, RICH_MAX);
    CHECK_EQ(rich_put(&a, 0, 0, "y", NULL, 1, 0), false);
    CHECK_EQ(rich_put(&a, 0, 1, "y", NULL, 1, 0), true);
    free(large);

    UNIT_TEST_MAIN_END("rich");
}
