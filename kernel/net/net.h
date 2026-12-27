/*
 * kernel/net/net.h - The IPv4 network stack over the Ethernet card
 * (drivers/net/e1000.h): ARP, IPv4, ICMP echo and UDP.
 *
 * There is no receive thread: frames are taken from the card whenever a
 * call here waits for something (net_poll()). Calls from different threads
 * take turns.
 */
#ifndef AUREON_KERNEL_NET_H
#define AUREON_KERNEL_NET_H

#include "lib/net/net.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct net_config {
    net_ip address;
    net_ip netmask;
    net_ip gateway;
    net_ip dns;
};

/* Set up the stack if there is a card, with QEMU's user-network addresses
 * until DHCP says otherwise. */
void net_init(void);

/* Ask a DHCP server for an address, gateway and DNS server, and use them;
 * logs the result. False (keeping the old ones) if none answered. */
bool net_dhcp(void);

/* Treat every lease as no longer than this (dhcplease= on the command line):
 * for testing its renewal. */
void net_limit_lease(uint32_t seconds);

/* The DHCP lease: the time left and how often it was renewed. False without
 * one (a fixed address, or a lease with no end). */
bool net_lease(uint32_t *seconds_left, uint32_t *renewals);

/* Whether there is a card; its MAC address and the configuration if so. */
bool net_info(uint8_t mac[6], struct net_config *config);

/* What the stack has counted since it started. */
struct net_stats {
    uint64_t frames_in, frames_out;
    uint64_t arp_in, icmp_in, udp_in, tcp_in;
    uint64_t ignored; /* not for us, or not understood */
};
void net_get_stats(struct net_stats *stats);

/* The ARP cache: up to `max` addresses with their MAC addresses. Returns
 * how many there are. */
size_t net_arp_entries(net_ip *ips, uint8_t (*macs)[6], size_t max);

/* Handle the frames that have arrived: answer ARP and pings, keep UDP
 * datagrams for net_udp_receive(). */
void net_poll(void);

/* Start the thread that handles what arrives while nothing else waits on
 * the network: woken by the card's interrupt, or every 10 ms without one. */
void net_start_receiver(void);

/* Interrupts the card has raised since net_start_receiver(). */
uint64_t net_interrupt_count(void);

/*
 * Send an ICMP echo request to `ip` and wait up to `timeout_ms` for the
 * reply. True with the round trip time in milliseconds and the reply's TTL
 * if one came. Up to eight threads may wait at once; one more gets false.
 */
bool net_ping(net_ip ip, uint16_t sequence, uint64_t timeout_ms, uint64_t *rtt_ms, uint8_t *ttl);

/* Send a UDP datagram (at most 1472 bytes). False if `ip` (or the
 * gateway) did not answer ARP. */
bool net_udp_send(net_ip ip, uint16_t source_port, uint16_t destination_port, const void *data,
                  size_t size);

/* Wait up to `timeout_ms` for a datagram to local port `port`. The port
 * is bound by this call or by a send from it, and stays bound 5 s after
 * either, so what arrives in between is kept (four datagrams).
 * Its size, or -1 if none came. */
long net_udp_receive(uint16_t port, void *buffer, size_t size, uint64_t timeout_ms, net_ip *from,
                     uint16_t *from_port);

/* For programs: hold local port `port` (0: any free one) until it is
 * closed. The port, or 0 if it is in use, is the DHCP client's, or
 * programs hold as many as they may. Send from it with net_udp_send(). */
uint16_t net_udp_open(uint16_t port);
long net_udp_receive_open(uint16_t port, void *buffer, size_t size, uint64_t timeout_ms,
                          net_ip *from, uint16_t *from_port);
void net_udp_close(uint16_t port);

enum net_lookup {
    NET_LOOKUP_FOUND,
    NET_LOOKUP_NO_ADDRESS,
    NET_LOOKUP_NO_NAME,
    NET_LOOKUP_FAILED,
    NET_LOOKUP_NO_ANSWER,
    NET_LOOKUP_BAD_NAME,
};

/*
 * The IPv4 address of `name`: itself if it is one, otherwise from the DNS
 * server at `server` (0: the configured one) and UDP `port`.
 */
enum net_lookup net_lookup(const char *name, net_ip server, uint16_t port, net_ip *ip);
const char *net_lookup_error(enum net_lookup result);

#endif /* AUREON_KERNEL_NET_H */
