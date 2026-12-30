/*
 * tests/unit/test_net.c - Host tests for lib/net/net.c.
 */
#include "lib/net/net.h"

#include "unit_test.h"

#include <string.h>

/* A plain checksum to compare with: sum 16-bit words, fold at the end. */
static uint16_t reference_checksum(const uint8_t *p, size_t n)
{
    uint64_t sum = 0;
    for (size_t i = 0; i < n; i += 2) {
        sum += (uint64_t)p[i] << 8 | (i + 1 < n ? p[i + 1] : 0);
    }
    while (sum >> 16) {
        sum = (sum & 0xffff) + (sum >> 16);
    }
    return (uint16_t)~sum;
}

static void test_checksum(void)
{
    /* The example IPv4 header from RFC 1071's usual illustration. */
    uint8_t header[20] = {0x45, 0x00, 0x00, 0x73, 0x00, 0x00, 0x40, 0x00, 0x40, 0x11,
                          0x00, 0x00, 0xc0, 0xa8, 0x00, 0x01, 0xc0, 0xa8, 0x00, 0xc7};
    CHECK_EQ(net_checksum(header, sizeof header), 0xb861);
    net_put16(header + 10, 0xb861);
    CHECK_EQ(net_checksum(header, sizeof header), 0);
    static uint8_t data[70000];
    for (size_t i = 0; i < sizeof data; i++) {
        data[i] = (uint8_t)(0xff - (i % 7 == 0 ? i : 0));
    }
    const size_t sizes[] = {0, 1, 2, 3, 59, 1500, 1501, 65535, 70000};
    for (size_t i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
        CHECK_EQ(net_checksum(data, sizes[i]), reference_checksum(data, sizes[i]));
    }
    /* Summing in pieces of even length gives the same. */
    CHECK_EQ(net_checksum_finish(net_sum(data + 100, 901, net_sum(data, 100, 0))),
             net_checksum(data, 1001));
}

static void test_ip_text(void)
{
    net_ip ip = 0;
    char text[NET_IP_TEXT_SIZE];
    CHECK_EQ(net_parse_ip("10.0.2.15", &ip), true);
    CHECK_EQ(ip, 0x0a00020fu);
    net_format_ip(ip, text);
    CHECK_EQ(strcmp(text, "10.0.2.15"), 0);
    CHECK_EQ(net_parse_ip("255.255.255.255", &ip), true);
    net_format_ip(ip, text);
    CHECK_EQ(strcmp(text, "255.255.255.255"), 0);
    net_format_ip(0, text);
    CHECK_EQ(strcmp(text, "0.0.0.0"), 0);
    net_format_ip(0xc0a8640a, text);
    CHECK_EQ(strcmp(text, "192.168.100.10"), 0);
    const char *bad[] = {"",        "1.2.3",    "1.2.3.4.",   "1.2.3.256", "1..2.3",
                         "a.b.c.d", "1.2.3.4x", "0001.2.3.4", " 1.2.3.4",  "1.2.3.-4"};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        CHECK_EQ(net_parse_ip(bad[i], &ip), false);
    }
    const uint8_t mac[6] = {0x52, 0x54, 0x00, 0x12, 0xab, 0xff};
    char mac_text[NET_MAC_TEXT_SIZE];
    net_format_mac(mac, mac_text);
    CHECK_EQ(strcmp(mac_text, "52:54:00:12:ab:ff"), 0);
}

static void test_eth_arp(void)
{
    const uint8_t a[6] = {1, 2, 3, 4, 5, 6}, b[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
    uint8_t frame[64];
    CHECK_EQ(net_eth_build(frame, 13, b, a, NET_ETHERTYPE_ARP), 0);
    CHECK_EQ(net_eth_build(frame, sizeof frame, b, a, NET_ETHERTYPE_ARP), NET_ETH_HEADER);
    struct net_arp request = {NET_ARP_REQUEST, {1, 2, 3, 4, 5, 6}, 0x0a00020f, {0}, 0x0a000202};
    CHECK_EQ(net_arp_build(frame + NET_ETH_HEADER, 27, &request), 0);
    CHECK_EQ(net_arp_build(frame + NET_ETH_HEADER, 50, &request), NET_ARP_SIZE);
    struct net_eth eth;
    CHECK_EQ(net_eth_parse(frame, NET_ETH_HEADER + NET_ARP_SIZE, &eth), true);
    CHECK_EQ(eth.type, NET_ETHERTYPE_ARP);
    CHECK_EQ(memcmp(eth.source, a, 6), 0);
    CHECK_EQ(memcmp(eth.destination, b, 6), 0);
    CHECK_EQ(eth.payload_size, NET_ARP_SIZE);
    struct net_arp parsed;
    CHECK_EQ(net_arp_parse(eth.payload, eth.payload_size, &parsed), true);
    CHECK_EQ(parsed.operation, NET_ARP_REQUEST);
    CHECK_EQ(parsed.sender_ip, 0x0a00020fu);
    CHECK_EQ(parsed.target_ip, 0x0a000202u);
    CHECK_EQ(memcmp(parsed.sender_mac, a, 6), 0);
    CHECK_EQ(net_arp_parse(eth.payload, NET_ARP_SIZE - 1, &parsed), false);
    frame[NET_ETH_HEADER + 7] = 3; /* operation 3 */
    CHECK_EQ(net_arp_parse(eth.payload, eth.payload_size, &parsed), false);
    CHECK_EQ(net_eth_parse(frame, 13, &eth), false);
}

static void test_ip_icmp(void)
{
    uint8_t packet[200];
    const char text[] = "ping data";
    const size_t icmp = net_icmp_echo_build(packet + NET_IP_HEADER, sizeof packet - NET_IP_HEADER,
                                            NET_ICMP_ECHO_REQUEST, 0x1234, 7, text, sizeof text);
    CHECK_EQ(icmp, NET_ICMP_HEADER + sizeof text);
    CHECK_EQ(net_ip_build(packet, sizeof packet, NET_PROTO_ICMP, 0x0a00020f, 0x0a000202, 99, icmp),
             NET_IP_HEADER);
    CHECK_EQ(reference_checksum(packet, NET_IP_HEADER), 0);
    struct net_ip_packet ip;
    /* Ethernet pads short frames: extra bytes after the total length. */
    CHECK_EQ(net_ip_parse(packet, NET_IP_HEADER + icmp + 10, &ip), true);
    CHECK_EQ(ip.protocol, NET_PROTO_ICMP);
    CHECK_EQ(ip.source, 0x0a00020fu);
    CHECK_EQ(ip.destination, 0x0a000202u);
    CHECK_EQ(ip.ttl, 64);
    CHECK_EQ(ip.payload_size, icmp);
    struct net_icmp_echo echo;
    CHECK_EQ(net_icmp_echo_parse(ip.payload, ip.payload_size, &echo), true);
    CHECK_EQ(echo.type, NET_ICMP_ECHO_REQUEST);
    CHECK_EQ(echo.id, 0x1234);
    CHECK_EQ(echo.sequence, 7);
    CHECK_EQ(echo.data_size, sizeof text);
    CHECK_EQ(memcmp(echo.data, text, sizeof text), 0);

    CHECK_EQ(net_ip_parse(packet, NET_IP_HEADER + icmp - 1, &ip), false); /* cut short */
    packet[NET_IP_HEADER + 9] ^= 1;
    CHECK_EQ(net_icmp_echo_parse(ip.payload, ip.payload_size, &echo), false);
    packet[NET_IP_HEADER + 9] ^= 1;
    packet[15] ^= 1; /* the source address */
    CHECK_EQ(net_ip_parse(packet, sizeof packet, &ip), false);
    packet[15] ^= 1;
    packet[6] = 0x20; /* more fragments */
    net_put16(packet + 10, 0);
    net_put16(packet + 10, net_checksum(packet, NET_IP_HEADER));
    CHECK_EQ(net_ip_parse(packet, sizeof packet, &ip), false);
    packet[0] = 0x65;
    CHECK_EQ(net_ip_parse(packet, sizeof packet, &ip), false);
    CHECK_EQ(net_icmp_echo_build(packet, 17, NET_ICMP_ECHO_REPLY, 1, 1, text, sizeof text), 0);
    CHECK_EQ(net_ip_build(packet, 19, NET_PROTO_ICMP, 1, 2, 3, 4), 0);
}

static void test_udp(void)
{
    uint8_t packet[100];
    memcpy(packet + NET_UDP_HEADER, "hello", 5);
    const size_t n = net_udp_build(packet, sizeof packet, 0x0a00020f, 0x0a000203, 4000, 53, 5);
    CHECK_EQ(n, 13);
    /* The checksum over pseudo-header and datagram, computed independently. */
    uint8_t whole[12 + 13];
    net_put32(whole, 0x0a00020f);
    net_put32(whole + 4, 0x0a000203);
    whole[8] = 0;
    whole[9] = NET_PROTO_UDP;
    net_put16(whole + 10, 13);
    memcpy(whole + 12, packet, 13);
    CHECK_EQ(reference_checksum(whole, sizeof whole), 0);
    struct net_udp udp;
    CHECK_EQ(net_udp_parse(packet, n + 3, 0x0a00020f, 0x0a000203, &udp), true);
    CHECK_EQ(udp.source_port, 4000);
    CHECK_EQ(udp.destination_port, 53);
    CHECK_EQ(udp.payload_size, 5);
    CHECK_EQ(memcmp(udp.payload, "hello", 5), 0);
    CHECK_EQ(net_udp_parse(packet, n, 0x0a00020f, 0x0a000204, &udp), false); /* other host */
    CHECK_EQ(net_udp_parse(packet, n - 1, 0x0a00020f, 0x0a000203, &udp), false);
    net_put16(packet + 6, 0); /* no checksum */
    CHECK_EQ(net_udp_parse(packet, n, 1, 2, &udp), true);
    net_put16(packet + 2, 0); /* to port 0 */
    CHECK_EQ(net_udp_parse(packet, n, 1, 2, &udp), false);
    CHECK_EQ(net_udp_build(packet, 10, 1, 2, 3, 4, 5), 0);
}

static void test_tcp(void)
{
    uint8_t packet[200];
    struct net_tcp syn = {.source_port = 50000,
                          .destination_port = 80,
                          .sequence = 0x01020304,
                          .acknowledgment = 0,
                          .flags = NET_TCP_SYN,
                          .window = 65535};
    CHECK_EQ(net_tcp_header_size(NET_TCP_SYN), 24);
    CHECK_EQ(net_tcp_header_size(NET_TCP_ACK | NET_TCP_PSH), 20);
    size_t n = net_tcp_build(packet, sizeof packet, 0x0a00020f, 0x0a000202, &syn, 1460, 0);
    CHECK_EQ(n, 24);
    CHECK_EQ(packet[12], 0x60);
    CHECK_EQ(packet[13], NET_TCP_SYN);
    /* The checksum, computed independently. */
    uint8_t whole[12 + 200];
    net_put32(whole, 0x0a00020f);
    net_put32(whole + 4, 0x0a000202);
    whole[8] = 0;
    whole[9] = NET_PROTO_TCP;
    net_put16(whole + 10, (uint16_t)n);
    memcpy(whole + 12, packet, n);
    CHECK_EQ(reference_checksum(whole, 12 + n), 0);
    struct net_tcp parsed;
    CHECK_EQ(net_tcp_parse(packet, n, 0x0a00020f, 0x0a000202, &parsed), true);
    CHECK_EQ(parsed.source_port, 50000);
    CHECK_EQ(parsed.destination_port, 80);
    CHECK_EQ(parsed.sequence, 0x01020304u);
    CHECK_EQ(parsed.flags, NET_TCP_SYN);
    CHECK_EQ(parsed.window, 65535);
    CHECK_EQ(parsed.mss, 1460);
    CHECK_EQ(parsed.payload_size, 0);
    CHECK_EQ(net_tcp_parse(packet, n, 0x0a00020f, 0x0a000203, &parsed), false);

    /* Data, odd-sized, after a header with NOP and timestamp options. */
    struct net_tcp data = {.source_port = 80,
                           .destination_port = 50000,
                           .sequence = 7,
                           .acknowledgment = 0x01020305,
                           .flags = NET_TCP_ACK | NET_TCP_PSH,
                           .window = 1000};
    memcpy(packet + 20, "GET / HTTP/1.0", 15);
    n = net_tcp_build(packet, sizeof packet, 1, 2, &data, 0, 15);
    CHECK_EQ(n, 35);
    CHECK_EQ(net_tcp_parse(packet, n, 1, 2, &parsed), true);
    CHECK_EQ(parsed.acknowledgment, 0x01020305u);
    CHECK_EQ(parsed.payload_size, 15);
    CHECK_EQ(memcmp(parsed.payload, "GET / HTTP/1.0", 15), 0);
    CHECK_EQ(parsed.mss, 0);
    uint8_t options[60] = {0};
    memcpy(options, packet, 20);
    options[12] = 0x80; /* 32 bytes */
    const uint8_t opts[12] = {1, 1, 8, 10, 0, 0, 0, 1, 0, 0, 0, 2};
    memcpy(options + 20, opts, sizeof opts);
    memcpy(options + 32, "xyz", 3);
    net_put16(options + 16, 0);
    net_put16(options + 16,
              net_checksum_finish(net_sum(options, 35, net_pseudo_sum(1, 2, NET_PROTO_TCP, 35))));
    CHECK_EQ(net_tcp_parse(options, 35, 1, 2, &parsed), true);
    CHECK_EQ(parsed.payload_size, 3);
    CHECK_EQ(parsed.payload[0], 'x');
    options[23] = 40; /* an option running past the header */
    net_put16(options + 16, 0);
    net_put16(options + 16,
              net_checksum_finish(net_sum(options, 35, net_pseudo_sum(1, 2, NET_PROTO_TCP, 35))));
    CHECK_EQ(net_tcp_parse(options, 35, 1, 2, &parsed), false);
    options[12] = 0xf0; /* a header longer than the segment */
    CHECK_EQ(net_tcp_parse(options, 35, 1, 2, &parsed), false);
    CHECK_EQ(net_tcp_build(packet, 23, 1, 2, &syn, 1460, 0), 0);
    CHECK_EQ(net_tcp_parse(packet, 19, 1, 2, &parsed), false);
}

int main(void)
{
    test_checksum();
    test_ip_text();
    test_eth_arp();
    test_ip_icmp();
    test_udp();
    test_tcp();
    UNIT_TEST_MAIN_END("net");
}
