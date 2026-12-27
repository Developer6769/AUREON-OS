/*
 * tests/unit/test_dns.c - Host tests for lib/net/dns.c.
 */
#include "lib/net/dns.h"

#include "unit_test.h"

#include <string.h>

/* Append bytes to a message being written. */
struct writer {
    uint8_t data[DNS_MESSAGE_MAX];
    size_t size;
};

static void put(struct writer *w, const void *bytes, size_t n)
{
    memcpy(w->data + w->size, bytes, n);
    w->size += n;
}

static void put16(struct writer *w, uint16_t v)
{
    net_put16(w->data + w->size, v);
    w->size += 2;
}

static void put_record(struct writer *w, const void *name, size_t name_size, uint16_t type,
                       const void *rdata, uint16_t rdata_size)
{
    put(w, name, name_size);
    put16(w, type);
    put16(w, 1);
    put16(w, 0);
    put16(w, 300); /* TTL */
    put16(w, rdata_size);
    put(w, rdata, rdata_size);
}

/* An answer to `query` with the header flags and answer count given. */
static void start_answer(struct writer *w, const uint8_t *query, size_t query_size, uint8_t rcode,
                         uint16_t answers)
{
    w->size = 0;
    put(w, query, query_size);
    w->data[2] |= 0x80;
    w->data[3] = 0x80 | rcode;
    net_put16(w->data + 6, answers);
}

int main(void)
{
    uint8_t query[DNS_MESSAGE_MAX];
    const size_t n = dns_build_query(query, sizeof query, 0xbeef, "www.Example.com.");
    const uint8_t expected[] = {0xbe, 0xef, 0x01, 0x00, 0,   1,   0,   0,   0,   0,   0,
                                0,    3,    'w',  'w',  'w', 7,   'E', 'x', 'a', 'm', 'p',
                                'l',  'e',  3,    'c',  'o', 'm', 0,   0,   1,   0,   1};
    CHECK_EQ(n, sizeof expected);
    CHECK_EQ(memcmp(query, expected, sizeof expected), 0);
    CHECK_EQ(dns_build_query(query, sizeof query, 1, "a"), 12 + 3 + 4);
    CHECK_EQ(dns_build_query(query, sizeof query, 1, ""), 0);
    CHECK_EQ(dns_build_query(query, sizeof query, 1, "."), 0);
    CHECK_EQ(dns_build_query(query, sizeof query, 1, "a..b"), 0);
    CHECK_EQ(dns_build_query(query, sizeof query, 1, ".a"), 0);
    CHECK_EQ(dns_build_query(query, sizeof query, 1, "a b.com"), 0);
    CHECK_EQ(dns_build_query(query, 20, 1, "example.com"), 0);
    char long_label[70];
    memset(long_label, 'x', 64);
    strcpy(long_label + 64, ".com");
    CHECK_EQ(dns_build_query(query, sizeof query, 1, long_label), 0);
    memmove(long_label + 63, long_label + 64, 5); /* a label of 63: the most allowed */
    CHECK_EQ(dns_build_query(query, sizeof query, 1, long_label) > 0, true);

    const size_t q = dns_build_query(query, sizeof query, 7, "aureon.test");
    struct writer w;
    net_ip ip = 0;
    const uint8_t pointer[2] = {0xc0, 12};
    const uint8_t address[4] = {192, 0, 2, 10};

    /* One A record, its name a pointer to the question. */
    start_answer(&w, query, q, 0, 1);
    put_record(&w, pointer, 2, 1, address, 4);
    CHECK_EQ(dns_parse_answer(w.data, w.size, 7, &ip), DNS_FOUND);
    CHECK_EQ(ip, 0xc000020au);
    CHECK_EQ(dns_parse_answer(w.data, w.size, 8, &ip), DNS_MALFORMED);
    CHECK_EQ(dns_parse_answer(w.data, w.size - 1, 7, &ip), DNS_MALFORMED);

    /* A CNAME first, then the A record of its target, in upper case. */
    const uint8_t target[] = {5, 'A', 'L', 'I', 'A', 'S', 4, 'T', 'E', 'S', 'T', 0};
    start_answer(&w, query, q, 0, 3);
    const uint8_t other[] = {5, 'o', 't', 'h', 'e', 'r', 0xc0, 19};
    put_record(&w, other, sizeof other, 1, "\x01\x02\x03\x04", 4); /* another name */
    put_record(&w, pointer, 2, 5, target, sizeof target);
    const uint8_t target_pointer[2] = {0xc0, (uint8_t)(q + 8 + 2 + 10 + 4 + 2 + 10)};
    const uint8_t alias_name[] = {5, 'a', 'l', 'i', 'a', 's', 0xc0, 19};
    put_record(&w, alias_name, sizeof alias_name, 1, address, 4);
    CHECK_EQ(dns_parse_answer(w.data, w.size, 7, &ip), DNS_FOUND);
    CHECK_EQ(ip, 0xc000020au);
    (void)target_pointer;

    /* The A record before the CNAME that leads to it. */
    start_answer(&w, query, q, 0, 2);
    put_record(&w, target, sizeof target, 1, "\x0a\x00\x00\x09", 4);
    put_record(&w, pointer, 2, 5, target, sizeof target);
    CHECK_EQ(dns_parse_answer(w.data, w.size, 7, &ip), DNS_FOUND);
    CHECK_EQ(ip, 0x0a000009u);

    start_answer(&w, query, q, 3, 0);
    CHECK_EQ(dns_parse_answer(w.data, w.size, 7, &ip), DNS_NO_NAME);
    start_answer(&w, query, q, 2, 0);
    CHECK_EQ(dns_parse_answer(w.data, w.size, 7, &ip), DNS_FAILED);
    start_answer(&w, query, q, 0, 0);
    CHECK_EQ(dns_parse_answer(w.data, w.size, 7, &ip), DNS_NO_ADDRESS);
    /* A pointer loop in an answer's name. */
    start_answer(&w, query, q, 0, 1);
    const uint8_t loop[2] = {0xc0, (uint8_t)q};
    put_record(&w, loop, 2, 1, address, 4);
    CHECK_EQ(dns_parse_answer(w.data, w.size, 7, &ip), DNS_NO_ADDRESS);
    /* A query, not an answer. */
    CHECK_EQ(dns_parse_answer(query, q, 7, &ip), DNS_MALFORMED);
    /* An answer count larger than what is there. */
    start_answer(&w, query, q, 0, 2);
    put_record(&w, pointer, 2, 5, target, sizeof target);
    CHECK_EQ(dns_parse_answer(w.data, w.size, 7, &ip), DNS_MALFORMED);
    UNIT_TEST_MAIN_END("dns");
}
