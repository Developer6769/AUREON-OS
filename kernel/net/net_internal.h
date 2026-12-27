/*
 * kernel/net/net_internal.h - What kernel/net/net.c offers the protocols built on
 * it (kernel/net/tcp.c), and what it calls in them. Not for other callers.
 *
 * "_locked" functions are called with the stack's lock held (net_lock()).
 */
#ifndef AUREON_KERNEL_NET_INTERNAL_H
#define AUREON_KERNEL_NET_INTERNAL_H

#include "lib/net/net.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void net_lock(void);
void net_unlock(void);

/* Handle the frames that have arrived. */
void net_poll_locked(void);

/* Give up the lock and the CPU for a moment, then take the lock again. */
void net_wait_locked(void);

uint64_t net_now_ms(void);
net_ip net_address(void);

/* The MAC address to send to for `ip`, asking with ARP if needed (which
 * waits, so frames are handled meanwhile). */
bool net_next_hop_locked(net_ip ip, uint8_t mac[6]);

/* The two frame buffers (NIC_FRAME_MAX bytes): frame_out for what a
 * caller sends, frame_reply for what is sent while handling a frame. The
 * IP payload starts at NET_ETH_HEADER + NET_IP_HEADER. */
uint8_t *net_frame_out(void);
uint8_t *net_frame_reply(void);

/* Add the Ethernet and IPv4 headers to the payload in `frame` and send it
 * to `mac`. */
bool net_send_ip_frame(uint8_t *frame, const uint8_t mac[6], net_ip destination, uint8_t protocol,
                       size_t payload_size);

/* In kernel/net/tcp.c: a TCP segment has arrived for our address. */
void tcp_input(const uint8_t source_mac[6], const struct net_ip_packet *ip);

#endif /* AUREON_KERNEL_NET_INTERNAL_H */
