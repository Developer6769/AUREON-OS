/*
 * lib/net/net.h - Building and checking network packets: Ethernet, ARP, IPv4,
 * ICMP echo, UDP, and the Internet checksum.
 *
 * Every function works on byte buffers in network byte order and never
 * reads or writes past the sizes given. Builders return the bytes written,
 * or 0 if the buffer is too small; parsers return false for anything
 * malformed. Pure computation, also compiled into the host-side unit tests
 * (tests/unit/test_net.c).
 */
#ifndef AUREON_LIB_NET_H
#define AUREON_LIB_NET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NET_ETH_HEADER    14
#define NET_IP_HEADER     20 /* without options, as built here */
#define NET_UDP_HEADER    8
#define NET_ICMP_HEADER   8
#define NET_ARP_SIZE      28
#define NET_ETHERTYPE_IP  0x0800
#define NET_ETHERTYPE_ARP 0x0806
#define NET_PROTO_ICMP    1
#define NET_PROTO_TCP     6
#define NET_PROTO_UDP     17
#define NET_IP_TEXT_SIZE  16 /* "255.255.255.255" and the NUL */
#define NET_MAC_TEXT_SIZE 18

typedef uint32_t net_ip; /* in host order: 10.0.2.15 is 0x0a00020f */

static inline uint16_t net_get16(const uint8_t *p)
{
    return (uint16_t)(p[0] << 8 | p[1]);
}

static inline uint32_t net_get32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static inline void net_put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static inline void net_put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

/* The ones' complement sum of `data`, added to `sum` (for pseudo-headers),
 * not yet folded or inverted. */
uint32_t net_sum(const void *data, size_t size, uint32_t sum);

/* Fold and invert a sum: the checksum to store. */
uint16_t net_checksum_finish(uint32_t sum);

/* The Internet checksum of `data`. */
uint16_t net_checksum(const void *data, size_t size);

/* "10.0.2.15"; false unless four decimal numbers 0-255 and nothing else. */
bool net_parse_ip(const char *text, net_ip *ip);
void net_format_ip(net_ip ip, char out[NET_IP_TEXT_SIZE]);
void net_format_mac(const uint8_t mac[6], char out[NET_MAC_TEXT_SIZE]);

/* ---- Ethernet ---------------------------------------------------------- */

struct net_eth {
    uint8_t destination[6];
    uint8_t source[6];
    uint16_t type;
    const uint8_t *payload;
    size_t payload_size;
};

size_t net_eth_build(uint8_t *out, size_t size, const uint8_t destination[6],
                     const uint8_t source[6], uint16_t type);
bool net_eth_parse(const uint8_t *frame, size_t size, struct net_eth *eth);

/* ---- ARP (IPv4 over Ethernet) -------------------------------------------- */

#define NET_ARP_REQUEST 1
#define NET_ARP_REPLY   2

struct net_arp {
    uint16_t operation;
    uint8_t sender_mac[6];
    net_ip sender_ip;
    uint8_t target_mac[6];
    net_ip target_ip;
};

size_t net_arp_build(uint8_t *out, size_t size, const struct net_arp *arp);
bool net_arp_parse(const uint8_t *data, size_t size, struct net_arp *arp);

/* ---- IPv4 ---------------------------------------------------------------- */

struct net_ip_packet {
    uint8_t protocol;
    uint8_t ttl;
    net_ip source;
    net_ip destination;
    const uint8_t *payload;
    size_t payload_size;
};

/* A header for `payload_size` bytes that follow it (not fragmented, TTL 64). */
size_t net_ip_build(uint8_t *out, size_t size, uint8_t protocol, net_ip source, net_ip destination,
                    uint16_t id, size_t payload_size);
/* Checks the version, header length and checksum, and that the whole packet
 * is there; refuses fragments. Bytes after the total length are ignored. */
bool net_ip_parse(const uint8_t *data, size_t size, struct net_ip_packet *ip);

/* ---- ICMP echo ----------------------------------------------------------- */

#define NET_ICMP_ECHO_REPLY   0
#define NET_ICMP_ECHO_REQUEST 8

struct net_icmp_echo {
    uint8_t type;
    uint16_t id;
    uint16_t sequence;
    const uint8_t *data;
    size_t data_size;
};

size_t net_icmp_echo_build(uint8_t *out, size_t size, uint8_t type, uint16_t id, uint16_t sequence,
                           const void *data, size_t data_size);
/* Echo requests and replies only, with a correct checksum. */
bool net_icmp_echo_parse(const uint8_t *data, size_t size, struct net_icmp_echo *echo);

/* ---- UDP and the TCP/UDP pseudo-header -------------------------------------- */

struct net_udp {
    uint16_t source_port;
    uint16_t destination_port;
    const uint8_t *payload;
    size_t payload_size;
};

/* The pseudo-header's part of a TCP or UDP checksum. */
uint32_t net_pseudo_sum(net_ip source, net_ip destination, uint8_t protocol, size_t length);

/* A UDP header and checksum for the `payload_size` bytes already in
 * out[NET_UDP_HEADER ...]. */
size_t net_udp_build(uint8_t *out, size_t size, net_ip source, net_ip destination,
                     uint16_t source_port, uint16_t destination_port, size_t payload_size);
/* Checks the length, and the checksum unless it is 0 (none sent). */
bool net_udp_parse(const uint8_t *data, size_t size, net_ip source, net_ip destination,
                   struct net_udp *udp);

/* ---- TCP ----------------------------------------------------------------- */

#define NET_TCP_HEADER 20 /* without options */
#define NET_TCP_FIN    0x01
#define NET_TCP_SYN    0x02
#define NET_TCP_RST    0x04
#define NET_TCP_PSH    0x08
#define NET_TCP_ACK    0x10

struct net_tcp {
    uint16_t source_port;
    uint16_t destination_port;
    uint32_t sequence;
    uint32_t acknowledgment;
    uint8_t flags;
    uint16_t window;
    uint16_t mss; /* from a SYN's MSS option, or 0 */
    const uint8_t *payload;
    size_t payload_size;
};

/* The TCP header size net_tcp_build() writes for `flags`: with an MSS
 * option on a SYN. */
size_t net_tcp_header_size(uint8_t flags);

/* A TCP header and checksum for the `payload_size` bytes already in
 * out[net_tcp_header_size(flags) ...]. `mss` goes into a SYN's option. */
size_t net_tcp_build(uint8_t *out, size_t size, net_ip source, net_ip destination,
                     const struct net_tcp *segment, uint16_t mss, size_t payload_size);
/* Checks the header length and the checksum. */
bool net_tcp_parse(const uint8_t *data, size_t size, net_ip source, net_ip destination,
                   struct net_tcp *tcp);

#endif /* AUREON_LIB_NET_H */
