/*
 * lib/net/dns.h - DNS (RFC 1035) messages for a stub resolver: a query for a
 * name's IPv4 address, and the answer to it.
 *
 * Pure computation, also compiled into the host-side unit tests
 * (tests/unit/test_dns.c).
 */
#ifndef AUREON_LIB_DNS_H
#define AUREON_LIB_DNS_H

#include "lib/net/net.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define DNS_PORT        53
#define DNS_MESSAGE_MAX 512 /* over UDP, without EDNS */
#define DNS_NAME_MAX    253

/* A recursive query for the A record of `name` ("example.com", an
 * optional final dot). The size, or 0 if the name is not valid. */
size_t dns_build_query(uint8_t *out, size_t size, uint16_t id, const char *name);

enum dns_result {
    DNS_FOUND,      /* *ip is the first A record */
    DNS_NO_ADDRESS, /* the name exists, with no A record */
    DNS_NO_NAME,    /* NXDOMAIN */
    DNS_FAILED,     /* the server failed or refused */
    DNS_MALFORMED,  /* not an answer to query `id`, or broken */
};

/* Read the answer to query `id`, following CNAMEs within it. */
enum dns_result dns_parse_answer(const uint8_t *data, size_t size, uint16_t id, net_ip *ip);

#endif /* AUREON_LIB_DNS_H */
