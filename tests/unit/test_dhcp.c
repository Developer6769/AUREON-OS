/*
 * tests/unit/test_dhcp.c - Host tests for lib/net/dhcp.c.
 */
#include "lib/net/dhcp.h"

#include "unit_test.h"

#include <string.h>

static const uint8_t mac[6] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x56};

/* A server's reply, as QEMU's user network sends one. */
static size_t make_reply(uint8_t *out, uint32_t xid, uint8_t type, bool truncate_option)
{
    memset(out, 0, DHCP_MESSAGE_MAX);
    out[0] = 2;
    out[1] = 1;
    out[2] = 6;
    net_put32(out + 4, xid);
    net_put32(out + 16, 0x0a00020f);
    memcpy(out + 28, mac, 6);
    net_put32(out + 236, 0x63825363);
    size_t n = 240;
    const uint8_t options[] = {
        53, 1, type, 54,  4,   10, 0,  2, 2,  0, 0, /* padding */
        1,  4, 255,  255, 255, 0,  3,  4, 10, 0, 2,    2,    6,  8, 10, 0,
        2,  3, 8,    8,   8,   8,  51, 4, 0,  1, 0x51, 0x80, 99, 2, 1,  2, /* unknown */
        255};
    memcpy(out + n, options, sizeof options);
    n += sizeof options;
    if (truncate_option) {
        out[n - 1] = 12; /* a hostname option running past the end */
        out[n] = 50;
        n++;
    }
    return n;
}

int main(void)
{
    uint8_t message[DHCP_MESSAGE_MAX];
    CHECK_EQ(dhcp_build(message, 299, DHCP_DISCOVER, 1, mac, 0, 0, NULL), 0);
    CHECK_EQ(dhcp_build(message, sizeof message, DHCP_DISCOVER, 0x11223344, mac, 0, 0, "aureon"),
             DHCP_BUILD_SIZE);
    CHECK_EQ(message[0], 1);
    CHECK_EQ(net_get32(message + 4), 0x11223344u);
    CHECK_EQ(net_get16(message + 10), 0x8000);
    CHECK_EQ(memcmp(message + 28, mac, 6), 0);
    CHECK_EQ(net_get32(message + 236), 0x63825363u);
    CHECK_EQ(message[240], 53);
    CHECK_EQ(message[242], DHCP_DISCOVER);
    CHECK_EQ(message[243], 55); /* parameter list, then the hostname */
    CHECK_EQ(message[248], 12);
    CHECK_EQ(memcmp(message + 250, "aureon", 6), 0);
    CHECK_EQ(message[256], 255);

    CHECK_EQ(
        dhcp_build(message, sizeof message, DHCP_REQUEST, 7, mac, 0x0a00020f, 0x0a000202, NULL),
        DHCP_BUILD_SIZE);
    CHECK_EQ(message[242], DHCP_REQUEST);
    CHECK_EQ(message[243], 50);
    CHECK_EQ(net_get32(message + 245), 0x0a00020fu);
    CHECK_EQ(message[249], 54);
    CHECK_EQ(net_get32(message + 251), 0x0a000202u);

    /* To renew: the address as the client's own, neither option. */
    CHECK_EQ(net_get32(message + 12), 0);
    CHECK_EQ(dhcp_build(message, sizeof message, DHCP_REQUEST, 7, mac, 0x0a00020f, 0, NULL),
             DHCP_BUILD_SIZE);
    CHECK_EQ(net_get16(message + 10), 0);
    CHECK_EQ(net_get32(message + 12), 0x0a00020fu);
    CHECK_EQ(message[242], DHCP_REQUEST);
    CHECK_EQ(message[243], 55);

    struct dhcp_reply reply;
    size_t n = make_reply(message, 42, DHCP_OFFER, false);
    CHECK_EQ(dhcp_parse(message, n, 42, mac, &reply), true);
    CHECK_EQ(reply.type, DHCP_OFFER);
    CHECK_EQ(reply.address, 0x0a00020fu);
    CHECK_EQ(reply.server, 0x0a000202u);
    CHECK_EQ(reply.netmask, 0xffffff00u);
    CHECK_EQ(reply.router, 0x0a000202u);
    CHECK_EQ(reply.dns, 0x0a000203u);
    CHECK_EQ(reply.lease, 86400u);
    n = make_reply(message, 42, DHCP_ACK, false);
    CHECK_EQ(dhcp_parse(message, n, 42, mac, &reply), true);
    CHECK_EQ(reply.type, DHCP_ACK);

    CHECK_EQ(dhcp_parse(message, n, 43, mac, &reply), false); /* another transaction */
    const uint8_t other[6] = {1, 2, 3, 4, 5, 6};
    CHECK_EQ(dhcp_parse(message, n, 42, other, &reply), false);
    CHECK_EQ(dhcp_parse(message, 239, 42, mac, &reply), false);
    n = make_reply(message, 42, DHCP_REQUEST, false); /* not from a server */
    CHECK_EQ(dhcp_parse(message, n, 42, mac, &reply), false);
    n = make_reply(message, 42, DHCP_ACK, true);
    CHECK_EQ(dhcp_parse(message, n, 42, mac, &reply), false);
    n = make_reply(message, 42, DHCP_NAK, false);
    message[0] = 1;
    CHECK_EQ(dhcp_parse(message, n, 42, mac, &reply), false);
    message[0] = 2;
    message[237] = 0; /* the cookie */
    CHECK_EQ(dhcp_parse(message, n, 42, mac, &reply), false);
    UNIT_TEST_MAIN_END("dhcp");
}
