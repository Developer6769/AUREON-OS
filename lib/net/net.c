/*
 * lib/net/net.c - Network packets. See net.h.
 */
#include "lib/net/net.h"

#include "lib/string.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

uint32_t net_sum(const void *data, size_t size, uint32_t sum)
{
    const uint8_t *p = data;
    size_t i = 0;
    for (; i + 1 < size; i += 2) {
        if (sum > 0xfff00000u) { /* fold before a carry could be lost */
            sum = (sum & 0xffffu) + (sum >> 16);
        }
        sum += net_get16(p + i);
    }
    if (i < size) {
        sum = (sum & 0xffffu) + (sum >> 16) + ((uint32_t)p[i] << 8);
    }
    return sum;
}

uint16_t net_checksum_finish(uint32_t sum)
{
    while ((sum >> 16) != 0) {
        sum = (sum & 0xffffu) + (sum >> 16);
    }
    return (uint16_t)~sum;
}

uint16_t net_checksum(const void *data, size_t size)
{
    return net_checksum_finish(net_sum(data, size, 0));
}

bool net_parse_ip(const char *text, net_ip *ip)
{
    net_ip result = 0;
    for (int part = 0; part < 4; part++) {
        if (part > 0 && *text++ != '.') {
            return false;
        }
        unsigned int value = 0;
        int digits = 0;
        while (*text >= '0' && *text <= '9') {
            value = value * 10 + (unsigned int)(*text++ - '0');
            if (++digits > 3) {
                return false;
            }
        }
        if (digits == 0 || value > 255) {
            return false;
        }
        result = result << 8 | value;
    }
    if (*text != '\0') {
        return false;
    }
    *ip = result;
    return true;
}

void net_format_ip(net_ip ip, char out[NET_IP_TEXT_SIZE])
{
    size_t n = 0;
    for (int part = 3; part >= 0; part--) {
        const unsigned int value = (ip >> (8 * part)) & 0xffu;
        if (value >= 100) {
            out[n++] = (char)('0' + value / 100);
        }
        if (value >= 10) {
            out[n++] = (char)('0' + value / 10 % 10);
        }
        out[n++] = (char)('0' + value % 10);
        if (part > 0) {
            out[n++] = '.';
        }
    }
    out[n] = '\0';
}

void net_format_mac(const uint8_t mac[6], char out[NET_MAC_TEXT_SIZE])
{
    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < 6; i++) {
        out[3 * i] = hex[mac[i] >> 4];
        out[3 * i + 1] = hex[mac[i] & 15];
        out[3 * i + 2] = i < 5 ? ':' : '\0';
    }
}

static void copy(uint8_t *to, const uint8_t *from, size_t n)
{
    memcpy(to, from, n);
}

/* ---- Ethernet ---------------------------------------------------------- */

size_t net_eth_build(uint8_t *out, size_t size, const uint8_t destination[6],
                     const uint8_t source[6], uint16_t type)
{
    if (size < NET_ETH_HEADER) {
        return 0;
    }
    copy(out, destination, 6);
    copy(out + 6, source, 6);
    net_put16(out + 12, type);
    return NET_ETH_HEADER;
}

bool net_eth_parse(const uint8_t *frame, size_t size, struct net_eth *eth)
{
    if (size < NET_ETH_HEADER) {
        return false;
    }
    copy(eth->destination, frame, 6);
    copy(eth->source, frame + 6, 6);
    eth->type = net_get16(frame + 12);
    eth->payload = frame + NET_ETH_HEADER;
    eth->payload_size = size - NET_ETH_HEADER;
    return true;
}

/* ---- ARP ----------------------------------------------------------------- */

size_t net_arp_build(uint8_t *out, size_t size, const struct net_arp *arp)
{
    if (size < NET_ARP_SIZE) {
        return 0;
    }
    net_put16(out, 1); /* Ethernet */
    net_put16(out + 2, NET_ETHERTYPE_IP);
    out[4] = 6;
    out[5] = 4;
    net_put16(out + 6, arp->operation);
    copy(out + 8, arp->sender_mac, 6);
    net_put32(out + 14, arp->sender_ip);
    copy(out + 18, arp->target_mac, 6);
    net_put32(out + 24, arp->target_ip);
    return NET_ARP_SIZE;
}

bool net_arp_parse(const uint8_t *data, size_t size, struct net_arp *arp)
{
    if (size < NET_ARP_SIZE || net_get16(data) != 1 || net_get16(data + 2) != NET_ETHERTYPE_IP ||
        data[4] != 6 || data[5] != 4) {
        return false;
    }
    arp->operation = net_get16(data + 6);
    if (arp->operation != NET_ARP_REQUEST && arp->operation != NET_ARP_REPLY) {
        return false;
    }
    copy(arp->sender_mac, data + 8, 6);
    arp->sender_ip = net_get32(data + 14);
    copy(arp->target_mac, data + 18, 6);
    arp->target_ip = net_get32(data + 24);
    return true;
}

/* ---- IPv4 ---------------------------------------------------------------- */

size_t net_ip_build(uint8_t *out, size_t size, uint8_t protocol, net_ip source, net_ip destination,
                    uint16_t id, size_t payload_size)
{
    if (size < NET_IP_HEADER || payload_size > 0xffffu - NET_IP_HEADER) {
        return 0;
    }
    out[0] = 0x45; /* version 4, 5 words */
    out[1] = 0;
    net_put16(out + 2, (uint16_t)(NET_IP_HEADER + payload_size));
    net_put16(out + 4, id);
    net_put16(out + 6, 0x4000); /* don't fragment */
    out[8] = 64;
    out[9] = protocol;
    net_put16(out + 10, 0);
    net_put32(out + 12, source);
    net_put32(out + 16, destination);
    net_put16(out + 10, net_checksum(out, NET_IP_HEADER));
    return NET_IP_HEADER;
}

bool net_ip_parse(const uint8_t *data, size_t size, struct net_ip_packet *ip)
{
    if (size < NET_IP_HEADER || (data[0] >> 4) != 4) {
        return false;
    }
    const size_t header = (size_t)(data[0] & 15) * 4;
    const size_t total = net_get16(data + 2);
    if (header < NET_IP_HEADER || total < header || total > size ||
        net_checksum(data, header) != 0) {
        return false;
    }
    /* More fragments, or not the first fragment. */
    if ((net_get16(data + 6) & 0x3fffu) != 0) {
        return false;
    }
    ip->ttl = data[8];
    ip->protocol = data[9];
    ip->source = net_get32(data + 12);
    ip->destination = net_get32(data + 16);
    ip->payload = data + header;
    ip->payload_size = total - header;
    return true;
}

/* ---- ICMP echo ----------------------------------------------------------- */

size_t net_icmp_echo_build(uint8_t *out, size_t size, uint8_t type, uint16_t id, uint16_t sequence,
                           const void *data, size_t data_size)
{
    if (size < NET_ICMP_HEADER || data_size > size - NET_ICMP_HEADER) {
        return 0;
    }
    out[0] = type;
    out[1] = 0;
    net_put16(out + 2, 0);
    net_put16(out + 4, id);
    net_put16(out + 6, sequence);
    copy(out + NET_ICMP_HEADER, data, data_size);
    net_put16(out + 2, net_checksum(out, NET_ICMP_HEADER + data_size));
    return NET_ICMP_HEADER + data_size;
}

bool net_icmp_echo_parse(const uint8_t *data, size_t size, struct net_icmp_echo *echo)
{
    if (size < NET_ICMP_HEADER || data[1] != 0 || net_checksum(data, size) != 0 ||
        (data[0] != NET_ICMP_ECHO_REPLY && data[0] != NET_ICMP_ECHO_REQUEST)) {
        return false;
    }
    echo->type = data[0];
    echo->id = net_get16(data + 4);
    echo->sequence = net_get16(data + 6);
    echo->data = data + NET_ICMP_HEADER;
    echo->data_size = size - NET_ICMP_HEADER;
    return true;
}

/* ---- UDP ----------------------------------------------------------------- */

uint32_t net_pseudo_sum(net_ip source, net_ip destination, uint8_t protocol, size_t length)
{
    return (source >> 16) + (source & 0xffffu) + (destination >> 16) + (destination & 0xffffu) +
           protocol + (uint32_t)length;
}

size_t net_udp_build(uint8_t *out, size_t size, net_ip source, net_ip destination,
                     uint16_t source_port, uint16_t destination_port, size_t payload_size)
{
    if (size < NET_UDP_HEADER || payload_size > size - NET_UDP_HEADER ||
        payload_size > 0xffffu - NET_UDP_HEADER) {
        return 0;
    }
    const size_t length = NET_UDP_HEADER + payload_size;
    net_put16(out, source_port);
    net_put16(out + 2, destination_port);
    net_put16(out + 4, (uint16_t)length);
    net_put16(out + 6, 0);
    uint16_t checksum = net_checksum_finish(
        net_sum(out, length, net_pseudo_sum(source, destination, NET_PROTO_UDP, length)));
    net_put16(out + 6, checksum == 0 ? 0xffff : checksum);
    return length;
}

bool net_udp_parse(const uint8_t *data, size_t size, net_ip source, net_ip destination,
                   struct net_udp *udp)
{
    if (size < NET_UDP_HEADER) {
        return false;
    }
    const size_t length = net_get16(data + 4);
    if (length < NET_UDP_HEADER || length > size) {
        return false;
    }
    if (net_get16(data + 6) != 0 &&
        net_checksum_finish(net_sum(
            data, length, net_pseudo_sum(source, destination, NET_PROTO_UDP, length))) != 0) {
        return false;
    }
    udp->source_port = net_get16(data);
    udp->destination_port = net_get16(data + 2);
    if (udp->destination_port == 0) {
        return false; /* no one's port: the receiver marks a free slot with it */
    }
    udp->payload = data + NET_UDP_HEADER;
    udp->payload_size = length - NET_UDP_HEADER;
    return true;
}

/* ---- TCP ----------------------------------------------------------------- */

size_t net_tcp_header_size(uint8_t flags)
{
    return (flags & NET_TCP_SYN) != 0 ? NET_TCP_HEADER + 4 : NET_TCP_HEADER;
}

size_t net_tcp_build(uint8_t *out, size_t size, net_ip source, net_ip destination,
                     const struct net_tcp *segment, uint16_t mss, size_t payload_size)
{
    const size_t header = net_tcp_header_size(segment->flags);
    if (size < header || payload_size > size - header || header + payload_size > 0xffffu) {
        return 0;
    }
    net_put16(out, segment->source_port);
    net_put16(out + 2, segment->destination_port);
    net_put32(out + 4, segment->sequence);
    net_put32(out + 8, segment->acknowledgment);
    out[12] = (uint8_t)(header / 4 << 4);
    out[13] = segment->flags;
    net_put16(out + 14, segment->window);
    net_put16(out + 16, 0);
    net_put16(out + 18, 0); /* urgent pointer */
    if (header > NET_TCP_HEADER) {
        out[20] = 2; /* MSS */
        out[21] = 4;
        net_put16(out + 22, mss);
    }
    const size_t length = header + payload_size;
    net_put16(out + 16,
              net_checksum_finish(net_sum(
                  out, length, net_pseudo_sum(source, destination, NET_PROTO_TCP, length))));
    return length;
}

bool net_tcp_parse(const uint8_t *data, size_t size, net_ip source, net_ip destination,
                   struct net_tcp *tcp)
{
    if (size < NET_TCP_HEADER) {
        return false;
    }
    const size_t header = (size_t)(data[12] >> 4) * 4;
    if (header < NET_TCP_HEADER || header > size ||
        net_checksum_finish(
            net_sum(data, size, net_pseudo_sum(source, destination, NET_PROTO_TCP, size))) != 0) {
        return false;
    }
    tcp->source_port = net_get16(data);
    tcp->destination_port = net_get16(data + 2);
    tcp->sequence = net_get32(data + 4);
    tcp->acknowledgment = net_get32(data + 8);
    tcp->flags = data[13];
    tcp->window = net_get16(data + 14);
    tcp->mss = 0;
    /* Options: look for MSS, skip the rest. */
    size_t i = NET_TCP_HEADER;
    while (i < header) {
        const uint8_t kind = data[i];
        if (kind == 0) {
            break;
        }
        if (kind == 1) {
            i++;
            continue;
        }
        if (i + 1 >= header || data[i + 1] < 2 || i + data[i + 1] > header) {
            return false;
        }
        if (kind == 2 && data[i + 1] == 4) {
            tcp->mss = net_get16(data + i + 2);
        }
        i += data[i + 1];
    }
    tcp->payload = data + header;
    tcp->payload_size = size - header;
    return true;
}
