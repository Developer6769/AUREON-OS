/*
 * lib/net/dhcp.h - DHCP (RFC 2131) messages for a client: DISCOVER and REQUEST
 * to send, OFFER, ACK and NAK to read.
 *
 * Pure computation, also compiled into the host-side unit tests
 * (tests/unit/test_dhcp.c).
 */
#ifndef AUREON_LIB_DHCP_H
#define AUREON_LIB_DHCP_H

#include "lib/net/net.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define DHCP_SERVER_PORT 67
#define DHCP_CLIENT_PORT 68
#define DHCP_MESSAGE_MAX 548 /* what a client must accept */
#define DHCP_BUILD_SIZE  300 /* what dhcp_build() writes */

enum dhcp_type {
    DHCP_DISCOVER = 1,
    DHCP_OFFER = 2,
    DHCP_REQUEST = 3,
    DHCP_ACK = 5,
    DHCP_NAK = 6,
};

/* A DISCOVER, or a REQUEST for `requested` from `server` (both ignored for
 * a DISCOVER), into `out` (DHCP_BUILD_SIZE bytes or more). A REQUEST with
 * `server` 0 is one to renew the lease of `requested`, which is in use. The
 * size, or 0. */
size_t dhcp_build(uint8_t *out, size_t size, enum dhcp_type type, uint32_t xid,
                  const uint8_t mac[6], net_ip requested, net_ip server, const char *hostname);

struct dhcp_reply {
    enum dhcp_type type;
    net_ip address; /* yiaddr */
    net_ip server;  /* option 54, or 0 */
    net_ip netmask; /* option 1, or 0 */
    net_ip router;  /* the first of option 3, or 0 */
    net_ip dns;     /* the first of option 6, or 0 */
    uint32_t lease; /* option 51 in seconds, or 0 */
};

/* A server's reply to us: transaction `xid` and our `mac`; OFFER, ACK or
 * NAK. False for anything else or anything malformed. */
bool dhcp_parse(const uint8_t *data, size_t size, uint32_t xid, const uint8_t mac[6],
                struct dhcp_reply *reply);

#endif /* AUREON_LIB_DHCP_H */
