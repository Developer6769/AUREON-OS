/*
 * lib/crypto/accounts.h - The table of user accounts and its text form.
 *
 * The text is a line "aureon-accounts 1 NEXT" (the next user id to give
 * out: an id is never given twice, so a new user cannot inherit files), and
 * a line per account: "name uid iterations salt hash", the last two in hex.
 *
 * Pure computation, also compiled into tests/unit/test_accounts.c.
 */
#ifndef AUREON_LIB_ACCOUNTS_H
#define AUREON_LIB_ACCOUNTS_H

#include "lib/crypto/sha256.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ACCOUNTS_MAX           16
#define ACCOUNT_NAME_MAX       15
#define ACCOUNT_SALT_SIZE      16
#define ACCOUNTS_FIRST_UID     1000
#define ACCOUNTS_TEXT_MAX      4096 /* the longest table fits */
#define ACCOUNT_ITERATIONS_MAX 10000000u

struct account {
    char name[ACCOUNT_NAME_MAX + 1];
    uint32_t uid; /* 0: root */
    uint32_t iterations;
    uint8_t salt[ACCOUNT_SALT_SIZE];
    uint8_t hash[SHA256_DIGEST_SIZE]; /* PBKDF2 of the password */
};

struct accounts {
    struct account list[ACCOUNTS_MAX];
    size_t count;
    uint32_t next_uid;
};

/* 1 to 15 of a-z, 0-9, '-' and '_', starting with a letter. */
bool account_valid_name(const char *name);

struct account *accounts_find(struct accounts *a, const char *name);

/* Add an account without a password; NULL if the name is not valid or
 * taken, or the table is full. "root" gets id 0, others the next one. */
struct account *accounts_add(struct accounts *a, const char *name);

void accounts_remove(struct accounts *a, struct account *account);

/* The table as text in out[0 .. ACCOUNTS_TEXT_MAX); its length. */
size_t accounts_format(const struct accounts *a, char *out);

/* Read what accounts_format() wrote. False for anything else, damaged or
 * cut short included; *a is then not to be used. */
bool accounts_parse(struct accounts *a, const char *text, size_t size);

#endif /* AUREON_LIB_ACCOUNTS_H */
