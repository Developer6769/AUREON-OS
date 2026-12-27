/*
 * kernel/net/tcp.h - TCP client connections over kernel/net/net.c.
 *
 * Connections are opened by us (no listening). Data is received in order
 * into a 64 KiB buffer per connection, whose free space is the window we
 * advertise; segments out of order are dropped and the peer resends them.
 * Sending waits for each segment's acknowledgment before the next (with
 * retransmission), which is plenty for requests.
 */
#ifndef AUREON_KERNEL_TCP_H
#define AUREON_KERNEL_TCP_H

#include "lib/net/net.h"

#include <stddef.h>
#include <stdint.h>

#define TCP_CONNECTIONS 8 /* listeners included */

enum tcp_error {
    TCP_OK = 0,
    TCP_TIMEOUT = -1,
    TCP_RESET = -2,        /* refused, or reset by the peer */
    TCP_NO_ROUTE = -3,     /* no ARP answer for the address or the gateway */
    TCP_NO_RESOURCES = -4, /* every connection in use, or out of memory */
    TCP_NO_NETWORK = -5,
    TCP_CLOSED = -6, /* sending after the connection ended */
    TCP_IN_USE = -7, /* a listener has the port already */
};

/* Connect to `ip`:`port`; a connection number (0 or more), or an error. */
int tcp_connect(net_ip ip, uint16_t port, uint64_t timeout_ms);

/* Listen on `port`: a listener's number (for tcp_accept() and, to stop,
 * tcp_close()), or an error. */
int tcp_listen(uint16_t port);

/* Wait up to `timeout_ms` for a connection to the listener; its number,
 * or an error (TCP_TIMEOUT). */
int tcp_accept(int listener, uint64_t timeout_ms);

/* Send all of `data`, several segments at a time within the peer's
 * window, and return once all of it is acknowledged: TCP_OK, or an error.
 * TCP_TIMEOUT if nothing new is acknowledged for `timeout_ms`. */
int tcp_send(int connection, const void *data, size_t size, uint64_t timeout_ms);

/*
 * Wait up to `timeout_ms` for data, and copy up to `size` bytes of it.
 * The count, 0 once the peer has closed and everything is read, or an
 * error.
 */
long tcp_receive(int connection, void *buffer, size_t size, uint64_t timeout_ms);

/* Close the connection (sending FIN if it is still open) and free it. */
void tcp_close(int connection);

const char *tcp_error_name(int error);

/* A connection, for netstat. */
struct tcp_info {
    const char *state; /* "listen", "syn-received", "syn-sent", "established", "closed" */
    net_ip remote;
    uint16_t local_port, remote_port;
    size_t queued; /* received bytes not yet read */
};

/* The connections in use, up to `max`. Returns how many there are. */
size_t tcp_list(struct tcp_info *info, size_t max);

#endif /* AUREON_KERNEL_TCP_H */
