/*
 * lib/crypto/accounts.c - The table of user accounts. See accounts.h.
 */
#include "lib/crypto/accounts.h"

#include "lib/format.h"
#include "lib/string.h"

#define HEADER "aureon-accounts 1 "

bool account_valid_name(const char *name)
{
    size_t n = 0;
    for (; name[n] != '\0'; n++) {
        const char c = name[n];
        const bool letter = c >= 'a' && c <= 'z';
        const bool other = (c >= '0' && c <= '9') || c == '-' || c == '_';
        if (n == ACCOUNT_NAME_MAX || !(letter || (n > 0 && other))) {
            return false;
        }
    }
    return n > 0;
}

struct account *accounts_find(struct accounts *a, const char *name)
{
    for (size_t i = 0; i < a->count; i++) {
        if (strcmp(a->list[i].name, name) == 0) {
            return &a->list[i];
        }
    }
    return NULL;
}

struct account *accounts_add(struct accounts *a, const char *name)
{
    if (!account_valid_name(name) || a->count == ACCOUNTS_MAX || accounts_find(a, name) != NULL) {
        return NULL;
    }
    if (a->next_uid < ACCOUNTS_FIRST_UID) {
        a->next_uid = ACCOUNTS_FIRST_UID;
    }
    const bool root = strcmp(name, "root") == 0;
    if (!root && a->next_uid == UINT32_MAX) {
        return NULL;
    }
    struct account *account = &a->list[a->count++];
    memset(account, 0, sizeof *account);
    memcpy(account->name, name, strlen(name) + 1);
    account->uid = root ? 0 : a->next_uid++;
    return account;
}

void accounts_remove(struct accounts *a, struct account *account)
{
    const size_t last = --a->count;
    if (account != &a->list[last]) {
        *account = a->list[last];
    }
    memset(&a->list[last], 0, sizeof a->list[last]);
}

static size_t put_text(char *out, const char *text)
{
    const size_t n = strlen(text);
    memcpy(out, text, n);
    return n;
}

static size_t put_number(char *out, uint64_t value)
{
    char number[FORMAT_DEC_U64_BUFFER_SIZE];
    format_dec_u64(number, sizeof number, value);
    return put_text(out, number);
}

static size_t put_hex(char *out, const uint8_t *bytes, size_t size)
{
    for (size_t i = 0; i < size; i++) {
        out[2 * i] = "0123456789abcdef"[bytes[i] >> 4];
        out[2 * i + 1] = "0123456789abcdef"[bytes[i] & 15];
    }
    return 2 * size;
}

size_t accounts_format(const struct accounts *a, char *out)
{
    size_t n = put_text(out, HEADER);
    n += put_number(out + n, a->next_uid);
    out[n++] = '\n';
    for (size_t i = 0; i < a->count; i++) {
        const struct account *account = &a->list[i];
        n += put_text(out + n, account->name);
        out[n++] = ' ';
        n += put_number(out + n, account->uid);
        out[n++] = ' ';
        n += put_number(out + n, account->iterations);
        out[n++] = ' ';
        n += put_hex(out + n, account->salt, sizeof account->salt);
        out[n++] = ' ';
        n += put_hex(out + n, account->hash, sizeof account->hash);
        out[n++] = '\n';
    }
    return n;
}

/* What is left to read. */
struct reader {
    const char *at, *end;
};

static bool take(struct reader *r, char c)
{
    if (r->at == r->end || *r->at != c) {
        return false;
    }
    r->at++;
    return true;
}

static bool take_number(struct reader *r, uint32_t *value)
{
    uint64_t v = 0;
    const char *start = r->at;
    while (r->at < r->end && *r->at >= '0' && *r->at <= '9') {
        v = v * 10 + (uint64_t)(*r->at++ - '0');
        if (v > UINT32_MAX) {
            return false;
        }
    }
    *value = (uint32_t)v;
    return r->at > start && (r->at - start == 1 || *start != '0');
}

static bool take_hex(struct reader *r, uint8_t *bytes, size_t size)
{
    for (size_t i = 0; i < 2 * size; i++) {
        const char c = r->at < r->end ? *r->at++ : '\0';
        const int digit = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (digit < 0) {
            return false;
        }
        bytes[i / 2] = (uint8_t)(bytes[i / 2] << 4 | digit);
    }
    return true;
}

bool accounts_parse(struct accounts *a, const char *text, size_t size)
{
    memset(a, 0, sizeof *a);
    struct reader r = {text, text + size};
    for (const char *c = HEADER; *c != '\0'; c++) {
        if (!take(&r, *c)) {
            return false;
        }
    }
    uint32_t next_uid;
    if (!take_number(&r, &next_uid) || next_uid < ACCOUNTS_FIRST_UID || !take(&r, '\n')) {
        return false;
    }
    a->next_uid = next_uid;
    while (r.at < r.end) {
        char name[ACCOUNT_NAME_MAX + 1];
        size_t n = 0;
        while (r.at < r.end && *r.at != ' ' && *r.at != '\0' && n < ACCOUNT_NAME_MAX) {
            name[n++] = *r.at++;
        }
        name[n] = '\0';
        struct account *account = accounts_add(a, name);
        a->next_uid = next_uid;
        if (account == NULL || !take(&r, ' ') || !take_number(&r, &account->uid) ||
            !take(&r, ' ') || !take_number(&r, &account->iterations) || !take(&r, ' ') ||
            !take_hex(&r, account->salt, sizeof account->salt) || !take(&r, ' ') ||
            !take_hex(&r, account->hash, sizeof account->hash) || !take(&r, '\n')) {
            return false;
        }
        if (account->iterations == 0 || account->iterations > ACCOUNT_ITERATIONS_MAX) {
            return false;
        }
        /* Only root has id 0, and no two accounts share one. */
        const bool root = strcmp(name, "root") == 0;
        if (root ? account->uid != 0
                 : account->uid < ACCOUNTS_FIRST_UID || account->uid >= next_uid) {
            return false;
        }
        for (size_t i = 0; i + 1 < a->count; i++) {
            if (a->list[i].uid == account->uid) {
                return false;
            }
        }
    }
    /* Without root's account the machine would be open to anyone. */
    return accounts_find(a, "root") != NULL;
}
