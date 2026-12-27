/*
 * lib/net/dhcp.c - DHCP client messages. See dhcp.h.
 *
 * The fixed BOOTP part is 236 bytes, then the magic cookie and options.
 */
#include "lib/net/dhcp.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define FIXED_SIZE   236
#define MAGIC_COOKIE 0x63825363u
#define OFF_OP       0
#define OFF_XID      4
#define OFF_FLAGS    10
#define OFF_CIADDR   12
#define OFF_YIADDR   16
#define OFF_CHADDR   28

#define OPT_PAD        0
#define OPT_NETMASK    1
#define OPT_ROUTER     3
#define OPT_DNS        6
#define OPT_HOSTNAME   12
#define OPT_REQUESTED  50
#define OPT_LEASE      51
#define OPT_OVERLOAD   52
#define OPT_TYPE       53
#define OPT_SERVER     54
#define OPT_PARAMETERS 55
#define OPT_END        255

size_t dhcp_build(uint8_t *out, size_t size, enum dhcp_type type, uint32_t xid,
                  const uint8_t mac[6], net_ip requested, net_ip server, const char *hostname)
{
    if (size < DHCP_BUILD_SIZE) {
        return 0;
    }
    for (size_t i = 0; i < DHCP_BUILD_SIZE; i++) {
        out[i] = 0;
    }
    out[OFF_OP] = 1; /* BOOTREQUEST */
    out[1] = 1;      /* Ethernet */
    out[2] = 6;
    net_put32(out + OFF_XID, xid);
    const bool renewing = type == DHCP_REQUEST && server == 0;
    if (renewing) {
        net_put32(out + OFF_CIADDR, requested);
    } else {
        net_put16(out + OFF_FLAGS, 0x8000); /* answer by broadcast: we have no address yet */
    }
    for (int i = 0; i < 6; i++) {
        out[OFF_CHADDR + i] = mac[i];
    }
    net_put32(out + FIXED_SIZE, MAGIC_COOKIE);
    size_t n = FIXED_SIZE + 4;
    out[n++] = OPT_TYPE;
    out[n++] = 1;
    out[n++] = (uint8_t)type;
    if (type == DHCP_REQUEST && !renewing) {
        out[n++] = OPT_REQUESTED;
        out[n++] = 4;
        net_put32(out + n, requested);
        n += 4;
        out[n++] = OPT_SERVER;
        out[n++] = 4;
        net_put32(out + n, server);
        n += 4;
    }
    out[n++] = OPT_PARAMETERS;
    out[n++] = 3;
    out[n++] = OPT_NETMASK;
    out[n++] = OPT_ROUTER;
    out[n++] = OPT_DNS;
    size_t length = 0;
    while (hostname != NULL && hostname[length] != '\0' && length < 32) {
        length++;
    }
    if (length > 0) {
        out[n++] = OPT_HOSTNAME;
        out[n++] = (uint8_t)length;
        for (size_t i = 0; i < length; i++) {
            out[n++] = (uint8_t)hostname[i];
        }
    }
    out[n++] = OPT_END;
    return DHCP_BUILD_SIZE; /* padded with zeros, as old servers expect */
}

bool dhcp_parse(const uint8_t *data, size_t size, uint32_t xid, const uint8_t mac[6],
                struct dhcp_reply *reply)
{
    if (size < FIXED_SIZE + 4 || data[OFF_OP] != 2 || data[1] != 1 || data[2] != 6 ||
        net_get32(data + OFF_XID) != xid || net_get32(data + FIXED_SIZE) != MAGIC_COOKIE) {
        return false;
    }
    for (int i = 0; i < 6; i++) {
        if (data[OFF_CHADDR + i] != mac[i]) {
            return false;
        }
    }
    *reply = (struct dhcp_reply){0};
    reply->address = net_get32(data + OFF_YIADDR);
    int type = 0;
    size_t i = FIXED_SIZE + 4;
    while (i < size) {
        const uint8_t code = data[i++];
        if (code == OPT_PAD) {
            continue;
        }
        if (code == OPT_END) {
            break;
        }
        if (i >= size || i + 1 + data[i] > size) {
            return false; /* runs past the end */
        }
        const size_t length = data[i++];
        const uint8_t *value = data + i;
        i += length;
        if (code == OPT_TYPE && length == 1) {
            type = value[0];
        } else if (code == OPT_NETMASK && length == 4) {
            reply->netmask = net_get32(value);
        } else if (code == OPT_ROUTER && length >= 4) {
            reply->router = net_get32(value);
        } else if (code == OPT_DNS && length >= 4) {
            reply->dns = net_get32(value);
        } else if (code == OPT_LEASE && length == 4) {
            reply->lease = net_get32(value);
        } else if (code == OPT_SERVER && length == 4) {
            reply->server = net_get32(value);
        }
    }
    if (type != DHCP_OFFER && type != DHCP_ACK && type != DHCP_NAK) {
        return false;
    }
    reply->type = (enum dhcp_type)type;
    return true;
}
