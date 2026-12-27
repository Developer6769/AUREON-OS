/*
 * tests/unit/test_accounts.c - Host tests for lib/crypto/accounts.c: names, ids,
 * the text form there and back, and damaged text.
 */
#include "lib/crypto/accounts.h"

#include "unit_test.h"

#include <stdlib.h>
#include <string.h>

static struct accounts table, back;
static char text[ACCOUNTS_TEXT_MAX], again[ACCOUNTS_TEXT_MAX];

static void fill(struct account *a, uint8_t seed)
{
    a->iterations = 1000u + seed;
    memset(a->salt, seed, sizeof a->salt);
    memset(a->hash, seed + 1, sizeof a->hash);
}

int main(void)
{
    CHECK_EQ(account_valid_name("alice"), 1);
    CHECK_EQ(account_valid_name("a-b_9"), 1);
    CHECK_EQ(account_valid_name("abcdefghijklmno"), 1);
    CHECK_EQ(account_valid_name("abcdefghijklmnop"), 0);
    static const char *const bad[] = {"", "Alice", "9a", "-a", "a b", "a/b", "..", "a~1", "a\n"};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        CHECK_EQ(account_valid_name(bad[i]), 0);
    }

    fill(accounts_add(&table, "root"), 1);
    fill(accounts_add(&table, "alice"), 2);
    fill(accounts_add(&table, "bob"), 3);
    CHECK_EQ(accounts_find(&table, "root")->uid, 0);
    CHECK_EQ(accounts_find(&table, "alice")->uid, 1000);
    CHECK_EQ(accounts_add(&table, "bob") == NULL, 1); /* taken */

    /* An id is never given again, also after the table was read back. */
    accounts_remove(&table, accounts_find(&table, "bob"));
    size_t size = accounts_format(&table, text);
    CHECK_EQ(accounts_parse(&back, text, size), 1);
    CHECK_EQ(accounts_find(&back, "bob") == NULL, 1);
    struct account *carol = accounts_add(&back, "carol");
    CHECK_EQ(carol->uid, 1002);
    fill(carol, 4);

    /* A full table there and back. */
    for (char name[] = "aaaaaaaaaaaaaaa"; back.count < ACCOUNTS_MAX; name[14]++) {
        fill(accounts_add(&back, name), 5);
    }
    CHECK_EQ(accounts_add(&back, "onemore") == NULL, 1);
    size = accounts_format(&back, text);
    CHECK_EQ(size < ACCOUNTS_TEXT_MAX, 1);
    CHECK_EQ(accounts_parse(&table, text, size), 1);
    CHECK_EQ(memcmp(&table, &back, sizeof table), 0);

    /* Cut short inside a line, or without root: refused. */
    for (size_t n = 0; n < size; n++) {
        const int whole_lines = n > 0 && text[n - 1] == '\n' && strstr(text, "root") < text + n;
        CHECK_EQ(accounts_parse(&table, text, n), whole_lines);
    }
    /* Ids that would make another user root, or two users one. */
    static const char zeros[] =
        " 1000 00000000000000000000000000000000 "
        "0000000000000000000000000000000000000000000000000000000000000000\n";
    static const char *const lines[][2] = {{"root 0", "alice 1000"},    {"root 0", "alice 0"},
                                           {"root 0", "alice 999"},     {"root 0", "alice 1005"},
                                           {"root 1000", "alice 1001"}, {"root 0", "root 0"},
                                           {"alice 1000", "bob 1000"}};
    for (size_t i = 0; i < sizeof lines / sizeof lines[0]; i++) {
        const int n = snprintf(text, sizeof text, "aureon-accounts 1 1005\n%s%s%s%s", lines[i][0],
                               zeros, lines[i][1], zeros);
        CHECK_EQ(accounts_parse(&table, text, (size_t)n), i == 0);
    }

    /* Random damage: refused, or a table that writes the same text. */
    size = accounts_format(&back, text);
    srand(1);
    for (int i = 0; i < 100000; i++) {
        char damaged[ACCOUNTS_TEXT_MAX];
        memcpy(damaged, text, size);
        for (int k = rand() % 3; k >= 0; k--) {
            damaged[(size_t)rand() % size] = (char)(rand() % 128);
        }
        if (accounts_parse(&table, damaged, size)) {
            CHECK_EQ(accounts_format(&table, again), size);
            CHECK_EQ(memcmp(again, damaged, size), 0);
        }
    }
    UNIT_TEST_MAIN_END("accounts");
}
