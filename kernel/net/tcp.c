/*
 * kernel/net/tcp.c - TCP connections, made or accepted. See tcp.h.
 *
 * Every function here takes the network stack's lock; tcp_input() is
 * called by kernel/net/net.c with it held.
 */
#include "kernel/net/tcp.h"

#include "drivers/net/nic.h"
#include "kernel/net/net.h"
#include "kernel/net/net_internal.h"
#include "kernel/random.h"
#include "lib/net/net.h"
#include "lib/net/tcp_congestion.h"
#include "lib/string.h"
#include "mm/kheap.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define BUFFER_SIZE    65536u
#define OUR_MSS        (NIC_FRAME_MAX - NET_ETH_HEADER - NET_IP_HEADER - NET_TCP_HEADER)
#define RETRANSMIT_MS  500 /* a FIN, and a closed window's probe */
#define CONNECT_RESEND 1000
#define FIRST_PORT     40000
/* A half-open connection (SYN answered, no ACK yet) is dropped after this,
 * and at most BACKLOG_MAX incoming connections wait for tcp_accept(), so
 * other hosts can never take every slot and stop outgoing connections. */
#define SYN_TIMEOUT_MS 5000
#define BACKLOG_MAX    (TCP_CONNECTIONS / 2)
#define LAST_PORT      60999

enum state {
    FREE,
    LISTEN,       /* a listener: takes SYNs for its port */
    SYN_RECEIVED, /* we answered a SYN; waiting for its ACK */
    SYN_SENT,
    ESTABLISHED,
    CLOSED, /* reset, or we have sent FIN: nothing more to send */
};

struct connection {
    enum state state;
    net_ip remote;
    uint16_t remote_port, local_port;
    uint8_t remote_mac[6];
    uint32_t send_unacked; /* the oldest sequence number not yet acknowledged */
    uint32_t send_next;
    uint32_t receive_next;
    uint16_t peer_mss;
    uint32_t peer_window;             /* bytes the peer last said it can take */
    uint32_t wait_mark;               /* send_unacked when tcp_send() began to wait */
    uint32_t wait_window;             /* and peer_window then */
    struct tcp_congestion congestion; /* set up by the first tcp_send() */
    uint32_t duplicates;              /* acknowledgements of send_unacked again, in a row */
    uint32_t recover;                 /* send_next at the last loss: no new one is seen before it */
    uint8_t *buffer;                  /* received data: a ring of BUFFER_SIZE bytes */
    size_t head, count;
    bool fin_received, reset;
    int listener;         /* for an incoming connection, the listener's number; else -1 */
    bool accepted;        /* handed out by tcp_accept() */
    uint64_t syn_time_ms; /* when a SYN_RECEIVED connection was made */
};

static struct connection connections[TCP_CONNECTIONS];

/* Sequence number comparisons, modulo 2^32. */
static bool seq_before(uint32_t a, uint32_t b)
{
    return (int32_t)(a - b) < 0;
}

static bool seq_after_or_equal(uint32_t a, uint32_t b)
{
    return !seq_before(a, b);
}

static uint16_t window(const struct connection *c)
{
    const size_t free = BUFFER_SIZE - c->count;
    return (uint16_t)(free > 0xffff ? 0xffff : free);
}

/* Send a segment with `payload_size` bytes already in place in `frame`. */
static bool send_segment(uint8_t *frame, struct connection *c, uint8_t flags, uint32_t sequence,
                         size_t payload_size)
{
    uint8_t *tcp = frame + NET_ETH_HEADER + NET_IP_HEADER;
    const struct net_tcp segment = {
        .source_port = c->local_port,
        .destination_port = c->remote_port,
        .sequence = sequence,
        .acknowledgment = (flags & NET_TCP_ACK) != 0 ? c->receive_next : 0,
        .flags = flags,
        .window = window(c),
    };
    const size_t n = net_tcp_build(tcp, NIC_FRAME_MAX - NET_ETH_HEADER - NET_IP_HEADER,
                                   net_address(), c->remote, &segment, OUR_MSS, payload_size);
    return n != 0 && net_send_ip_frame(frame, c->remote_mac, c->remote, NET_PROTO_TCP, n);
}

/* An acknowledgment of everything received so far (while handling input). */
static void send_ack(struct connection *c)
{
    send_segment(net_frame_reply(), c, NET_TCP_ACK, c->send_next, 0);
}

/* Answer a segment for no connection with a reset (RFC 793, "CLOSED"). */
static void send_reset(const uint8_t mac[6], const struct net_ip_packet *ip,
                       const struct net_tcp *in)
{
    if ((in->flags & NET_TCP_RST) != 0) {
        return;
    }
    struct connection c = {.remote = ip->source,
                           .remote_port = in->source_port,
                           .local_port = in->destination_port,
                           .count = BUFFER_SIZE};
    for (int i = 0; i < 6; i++) {
        c.remote_mac[i] = mac[i];
    }
    if ((in->flags & NET_TCP_ACK) != 0) {
        send_segment(net_frame_reply(), &c, NET_TCP_RST, in->acknowledgment, 0);
    } else {
        const uint32_t length = (uint32_t)in->payload_size + ((in->flags & NET_TCP_SYN) != 0) +
                                ((in->flags & NET_TCP_FIN) != 0);
        c.receive_next = in->sequence + length;
        send_segment(net_frame_reply(), &c, NET_TCP_RST | NET_TCP_ACK, 0, 0);
    }
}

/* Another host must not guess it, or it could inject into or reset the
 * connection without seeing its traffic. */
static uint32_t initial_sequence(void)
{
    return random_u32();
}

/* A local port for a new connection: at random, and none in use, so the
 * next one cannot be guessed either. 0 if every try was taken. */
static uint16_t pick_local_port(void)
{
    for (int attempt = 0; attempt < 64; attempt++) {
        const uint16_t port = (uint16_t)(FIRST_PORT + random_below(LAST_PORT - FIRST_PORT + 1));
        bool used = false;
        for (int i = 0; i < TCP_CONNECTIONS; i++) {
            used |= connections[i].state != FREE && connections[i].local_port == port;
        }
        if (!used) {
            return port;
        }
    }
    return 0;
}

/* The most data the peer takes in a segment, from its MSS option (0: none
 * given, RFC 9293's 536). No real peer offers under 64; one that does would
 * have us send a frame for every few bytes. */
static uint16_t segment_limit(uint16_t offered)
{
    return offered == 0 ? 536 : offered < 64 ? 64 : offered;
}

static void release(struct connection *c);

/* Free the half-open connections whose ACK never came. */
static void expire_half_open(void)
{
    const uint64_t now = net_now_ms();
    for (int i = 0; i < TCP_CONNECTIONS; i++) {
        struct connection *k = &connections[i];
        if (k->state == SYN_RECEIVED && now - k->syn_time_ms >= SYN_TIMEOUT_MS) {
            release(k);
        }
    }
}

/* A SYN for a listener's port: a new connection, answered with SYN-ACK. */
static void accept_syn(int listener, const uint8_t mac[6], const struct net_ip_packet *ip,
                       const struct net_tcp *in)
{
    expire_half_open();
    struct connection *c = NULL;
    int waiting = 0; /* incoming connections not yet accepted */
    for (int i = 0; i < TCP_CONNECTIONS; i++) {
        const struct connection *k = &connections[i];
        if (k->state != FREE && k->state != LISTEN && k->listener >= 0 && !k->accepted) {
            waiting++;
        }
        if (k->state == FREE && c == NULL) {
            c = &connections[i];
        }
    }
    if (waiting >= BACKLOG_MAX) {
        c = NULL;
    }
    uint8_t *buffer = c != NULL ? kmalloc(BUFFER_SIZE) : NULL;
    if (buffer == NULL) {
        send_reset(mac, ip, in); /* full: refuse */
        return;
    }
    const uint32_t initial = initial_sequence();
    *c = (struct connection){
        .state = SYN_RECEIVED,
        .remote = ip->source,
        .remote_port = in->source_port,
        .local_port = in->destination_port,
        .send_unacked = initial,
        .send_next = initial + 1, /* our SYN */
        .receive_next = in->sequence + 1,
        .peer_mss = segment_limit(in->mss),
        .peer_window = in->window,
        .buffer = buffer,
        .listener = listener,
        .syn_time_ms = net_now_ms(),
    };
    for (int i = 0; i < 6; i++) {
        c->remote_mac[i] = mac[i];
    }
    send_segment(net_frame_reply(), c, NET_TCP_SYN | NET_TCP_ACK, initial, 0);
}

void tcp_input(const uint8_t source_mac[6], const struct net_ip_packet *ip)
{
    struct net_tcp in;
    /* A connection is between two hosts: a segment to the broadcast address, or
     * from one that is no host's, is dropped (RFC 1122, 4.2.3.10). The answer
     * would go to every host. */
    if (ip->destination != net_address() || ip->source == net_address() || ip->source == 0 ||
        ip->source >> 28 >= 0xe) {
        return;
    }
    if (!net_tcp_parse(ip->payload, ip->payload_size, ip->source, ip->destination, &in)) {
        return;
    }
    struct connection *c = NULL;
    for (int i = 0; i < TCP_CONNECTIONS; i++) {
        struct connection *k = &connections[i];
        if (k->state != FREE && k->state != LISTEN && k->remote == ip->source &&
            k->remote_port == in.source_port && k->local_port == in.destination_port) {
            c = k;
        }
    }
    if (c == NULL && (in.flags & (NET_TCP_SYN | NET_TCP_ACK | NET_TCP_RST)) == NET_TCP_SYN) {
        for (int i = 0; i < TCP_CONNECTIONS; i++) {
            if (connections[i].state == LISTEN &&
                connections[i].local_port == in.destination_port) {
                accept_syn(i, source_mac, ip, &in);
                return;
            }
        }
    }
    if (c == NULL) {
        send_reset(source_mac, ip, &in);
        return;
    }
    if (c->state == SYN_RECEIVED) {
        if ((in.flags & NET_TCP_RST) != 0) {
            if (in.sequence == c->receive_next) {
                release(c); /* never accepted: no one holds it */
            }
            return;
        }
        if ((in.flags & NET_TCP_SYN) != 0) { /* our SYN-ACK was lost */
            send_segment(net_frame_reply(), c, NET_TCP_SYN | NET_TCP_ACK, c->send_unacked, 0);
            return;
        }
        if ((in.flags & NET_TCP_ACK) == 0 || in.acknowledgment != c->send_next) {
            return;
        }
        c->send_unacked = in.acknowledgment;
        c->peer_window = in.window;
        c->state = ESTABLISHED; /* and any data with the ACK is taken below */
    }
    if ((in.flags & NET_TCP_RST) != 0) {
        /* Believe it only if it is in our window (or answers our SYN). */
        if (c->state == SYN_SENT
                ? (in.flags & NET_TCP_ACK) != 0 && in.acknowledgment == c->send_next
                : in.sequence == c->receive_next) {
            c->reset = true;
            c->state = CLOSED;
        }
        return;
    }
    if (c->state == SYN_SENT) {
        if ((in.flags & (NET_TCP_SYN | NET_TCP_ACK)) == (NET_TCP_SYN | NET_TCP_ACK) &&
            in.acknowledgment == c->send_next) {
            c->receive_next = in.sequence + 1;
            c->send_unacked = in.acknowledgment;
            c->peer_mss = segment_limit(in.mss);
            c->peer_window = in.window;
            c->state = ESTABLISHED;
            send_ack(c);
        }
        return;
    }
    if ((in.flags & NET_TCP_SYN) != 0) {
        send_ack(c); /* not on an open connection: old or forged (RFC 5961, 4.2) */
        return;
    }
    if ((in.flags & NET_TCP_ACK) != 0 && seq_after_or_equal(in.acknowledgment, c->send_unacked) &&
        seq_after_or_equal(c->send_next, in.acknowledgment)) {
        if (in.acknowledgment != c->send_unacked) {
            c->duplicates = 0;
        } else if (in.payload_size == 0 && (in.flags & NET_TCP_FIN) == 0 &&
                   in.window == c->peer_window && c->send_unacked != c->send_next) {
            c->duplicates++; /* it got a segment, but not the one it needs next */
        }
        /* No window scaling is offered, so the window is in bytes. */
        c->send_unacked = in.acknowledgment;
        c->peer_window = in.window;
    }
    bool acknowledge = in.payload_size > 0 || (in.flags & NET_TCP_FIN) != 0;
    if (in.sequence == c->receive_next && !c->fin_received) {
        /* In order: keep what fits; the peer resends the rest. */
        size_t take = in.payload_size;
        if (take > BUFFER_SIZE - c->count) {
            take = BUFFER_SIZE - c->count;
        }
        for (size_t i = 0; i < take; i++) {
            c->buffer[(c->head + c->count + i) % BUFFER_SIZE] = in.payload[i];
        }
        c->count += take;
        c->receive_next += (uint32_t)take;
        if ((in.flags & NET_TCP_FIN) != 0 && take == in.payload_size) {
            c->receive_next++;
            c->fin_received = true;
        }
    }
    if (acknowledge) {
        send_ack(c);
    }
}

/* Wait until `done` holds for `c`, up to `until`; false on timeout. */
static bool wait_until(struct connection *c, bool (*done)(const struct connection *),
                       uint64_t until)
{
    for (;;) {
        net_poll_locked();
        if (done(c)) {
            return true;
        }
        if (net_now_ms() >= until) {
            return false;
        }
        net_wait_locked();
    }
}

static bool connected_or_reset(const struct connection *c)
{
    return c->state != SYN_SENT;
}

static bool all_acknowledged(const struct connection *c)
{
    return c->send_unacked == c->send_next || c->reset;
}

/* Duplicate acknowledgements say the segment at send_unacked was lost (and
 * not only that segments of before the last loss came twice). */
static bool loss_seen(const struct connection *c)
{
    return c->duplicates >= TCP_DUPLICATE_ACKS && !c->congestion.recovering &&
           seq_after_or_equal(c->send_unacked, c->recover);
}

/* Since tcp_send() began to wait: something new acknowledged, the window
 * opened wider, a segment lost, or a reset. */
static bool progressed(const struct connection *c)
{
    return c->send_unacked != c->wait_mark || c->peer_window > c->wait_window || loss_seen(c) ||
           c->reset;
}

static bool readable(const struct connection *c)
{
    return c->count > 0 || c->fin_received || c->reset;
}

static void release(struct connection *c)
{
    if (c->state == LISTEN) {
        /* Its connections not yet accepted go with it. */
        const int self = (int)(c - connections);
        for (int i = 0; i < TCP_CONNECTIONS; i++) {
            struct connection *k = &connections[i];
            if (k->state != FREE && k->state != LISTEN && k->listener == self && !k->accepted) {
                release(k);
            }
        }
    }
    if (c->buffer != NULL) {
        kfree(c->buffer);
    }
    *c = (struct connection){.state = FREE, .listener = -1};
}

size_t tcp_list(struct tcp_info *info, size_t max)
{
    static const char *const names[] = {"free",     "listen",      "syn-received",
                                        "syn-sent", "established", "closed"};
    size_t n = 0;
    for (int i = 0; i < TCP_CONNECTIONS; i++) {
        const struct connection *c = &connections[i];
        if (c->state == FREE) {
            continue;
        }
        if (n < max) {
            info[n] = (struct tcp_info){.state = names[c->state],
                                        .remote = c->remote,
                                        .local_port = c->local_port,
                                        .remote_port = c->remote_port,
                                        .queued = c->count};
        }
        n++;
    }
    return n;
}

static struct connection *get(int connection)
{
    if (connection < 0 || connection >= TCP_CONNECTIONS || connections[connection].state == FREE) {
        return NULL;
    }
    return &connections[connection];
}

int tcp_connect(net_ip ip, uint16_t port, uint64_t timeout_ms)
{
    uint8_t mac[6];
    struct net_config config;
    if (!net_info(mac, &config) || config.address == 0) {
        return TCP_NO_NETWORK;
    }
    net_lock();
    expire_half_open();
    int slot = -1;
    for (int i = 0; i < TCP_CONNECTIONS && slot < 0; i++) {
        if (connections[i].state == FREE) {
            slot = i;
        }
    }
    uint8_t *buffer = slot >= 0 ? kmalloc(BUFFER_SIZE) : NULL;
    if (buffer == NULL) {
        net_unlock();
        return TCP_NO_RESOURCES;
    }
    struct connection *c = &connections[slot];
    *c = (struct connection){
        .state = SYN_SENT, .remote = ip, .remote_port = port, .buffer = buffer, .listener = -1};
    c->local_port = pick_local_port();
    if (c->local_port == 0) {
        release(c);
        net_unlock();
        return TCP_NO_RESOURCES;
    }
    /* Before anything waits, and so lets the receiver look at `c`: an
     * answer must acknowledge this number, which only the peer is told. */
    const uint32_t initial = initial_sequence();
    c->send_unacked = initial;
    c->send_next = initial + 1; /* the SYN */
    if (!net_next_hop_locked(ip, c->remote_mac)) {
        release(c);
        net_unlock();
        return TCP_NO_ROUTE;
    }
    const uint64_t until = net_now_ms() + timeout_ms;
    int result = TCP_TIMEOUT;
    while (net_now_ms() < until) {
        send_segment(net_frame_out(), c, NET_TCP_SYN, initial, 0);
        const uint64_t resend = net_now_ms() + CONNECT_RESEND;
        if (wait_until(c, connected_or_reset, resend < until ? resend : until)) {
            result = c->reset ? TCP_RESET : slot;
            break;
        }
    }
    if (result < 0) {
        release(c);
    }
    net_unlock();
    return result;
}

int tcp_listen(uint16_t port)
{
    uint8_t mac[6];
    struct net_config config;
    if (!net_info(mac, &config) || config.address == 0) {
        return TCP_NO_NETWORK;
    }
    net_lock();
    int slot = -1;
    for (int i = 0; i < TCP_CONNECTIONS; i++) {
        if (connections[i].state == LISTEN && connections[i].local_port == port) {
            net_unlock();
            return TCP_IN_USE;
        }
        if (connections[i].state == FREE && slot < 0) {
            slot = i;
        }
    }
    if (slot >= 0) {
        connections[slot] =
            (struct connection){.state = LISTEN, .local_port = port, .listener = -1};
    }
    net_unlock();
    return slot >= 0 ? slot : TCP_NO_RESOURCES;
}

int tcp_accept(int listener, uint64_t timeout_ms)
{
    net_lock();
    const struct connection *l = get(listener);
    if (l == NULL || l->state != LISTEN) {
        net_unlock();
        return TCP_CLOSED;
    }
    const uint64_t until = net_now_ms() + timeout_ms;
    for (;;) {
        net_poll_locked();
        for (int i = 0; i < TCP_CONNECTIONS; i++) {
            struct connection *k = &connections[i];
            if (k->listener == listener && !k->accepted &&
                (k->state == ESTABLISHED || k->state == CLOSED)) {
                k->accepted = true;
                net_unlock();
                return i;
            }
        }
        if (net_now_ms() >= until) {
            net_unlock();
            return TCP_TIMEOUT;
        }
        net_wait_locked();
    }
}

/* Send bytes[offset..offset + n) of a send that began at sequence `first`.
 * False if the card had no room for it. */
static bool send_piece(struct connection *c, const uint8_t *bytes, uint32_t first, size_t offset,
                       size_t n)
{
    memcpy(net_frame_out() + NET_ETH_HEADER + NET_IP_HEADER + NET_TCP_HEADER, bytes + offset, n);
    return send_segment(net_frame_out(), c, NET_TCP_ACK | NET_TCP_PSH, first + (uint32_t)offset, n);
}

/*
 * Keep sending while the bytes in flight stay within the peer's window and
 * the congestion window (lib/net/tcp_congestion.h), then wait for
 * acknowledgements. Three duplicates of one mean a lost segment: that one
 * is sent again at once, and after each partial acknowledgement the next
 * hole's, until everything sent before the loss has arrived. If nothing is
 * acknowledged for the timeout, go back and send everything again from the
 * oldest byte not acknowledged. The data stays in the caller's buffer until
 * every byte is acknowledged, so it needs no copy. A zero window is probed
 * with one byte each RETRANSMIT_MS. Gives up after `timeout_ms` with no
 * progress.
 */
static int send_locked(struct connection *c, const uint8_t *bytes, size_t size, uint64_t timeout_ms)
{
    size_t segment = c->peer_mss < OUR_MSS ? c->peer_mss : OUR_MSS;
    if (segment == 0) {
        segment = 1;
    }
    struct tcp_congestion *congestion = &c->congestion;
    const uint32_t first = c->send_next; /* the sequence number of bytes[0] */
    if (congestion->segment == 0) {
        tcp_congestion_init(congestion, (uint32_t)segment);
    }
    /* Everything before is acknowledged: no loss of before matters. */
    tcp_congestion_recovered(congestion);
    c->recover = first;
    c->duplicates = 0;
    size_t sent = 0; /* bytes sent at least once, or resent up to */
    size_t acknowledged = 0;
    uint64_t progress_at = net_now_ms(); /* when something was last acknowledged */
    bool timing = false;                 /* a segment sent once, for the round trip: */
    size_t timed_end = 0;                /* where it ends */
    uint64_t timed_at = 0;               /* when it was sent */
    int result = TCP_OK;
    while (acknowledged < size) {
        /* Fill the window. */
        size_t window = c->peer_window < congestion->window ? c->peer_window : congestion->window;
        if (window == 0 && sent == acknowledged && net_now_ms() - progress_at >= RETRANSMIT_MS) {
            window = 1; /* a probe, so a reopened window is heard of */
        }
        while (sent < size && sent - acknowledged < window) {
            size_t n = size - sent;
            if (n > segment) {
                n = segment;
            }
            if (n > window - (sent - acknowledged)) {
                n = window - (sent - acknowledged);
            }
            if (!send_piece(c, bytes, first, sent, n)) {
                break; /* the card is busy: more after the next acknowledgement */
            }
            sent += n;
            if (seq_before(c->send_next, first + (uint32_t)sent)) {
                c->send_next = first + (uint32_t)sent;
                if (!timing) {
                    timing = true;
                    timed_end = sent;
                    timed_at = net_now_ms();
                }
            }
        }
        /* Wait for an acknowledgement, at most until a resend is due. */
        const uint64_t resend_ms = c->peer_window == 0 ? RETRANSMIT_MS : congestion->timeout_ms;
        c->wait_mark = c->send_unacked;
        c->wait_window = c->peer_window;
        const uint64_t until = net_now_ms() + resend_ms;
        wait_until(c, progressed, until);
        if (c->reset || c->state != ESTABLISHED) {
            result = c->reset ? TCP_RESET : TCP_CLOSED;
            break;
        }
        const uint32_t in_flight = c->send_next - c->send_unacked;
        const size_t now_acknowledged = (size_t)(c->send_unacked - first);
        if (now_acknowledged > acknowledged && now_acknowledged <= size) {
            if (timing && now_acknowledged >= timed_end) {
                tcp_congestion_round_trip(congestion, (uint32_t)(net_now_ms() - timed_at));
                timing = false;
            }
            tcp_congestion_acknowledged(congestion, (uint32_t)(now_acknowledged - acknowledged));
            acknowledged = now_acknowledged;
            progress_at = net_now_ms();
            if (sent < acknowledged) {
                sent = acknowledged;
            }
            if (congestion->recovering) {
                if (seq_after_or_equal(c->send_unacked, c->recover)) {
                    tcp_congestion_recovered(congestion);
                } else { /* the next hole */
                    const size_t left = sent - acknowledged;
                    send_piece(c, bytes, first, acknowledged, left < segment ? left : segment);
                }
            }
        } else if (loss_seen(c) && sent > acknowledged) {
            tcp_congestion_lost(congestion, in_flight);
            c->recover = c->send_next;
            timing = false; /* its acknowledgement could be for either copy */
            const size_t left = sent - acknowledged;
            send_piece(c, bytes, first, acknowledged, left < segment ? left : segment);
        } else if (net_now_ms() >= until || net_now_ms() - progress_at >= resend_ms) {
            if (net_now_ms() - progress_at >= timeout_ms) {
                result = TCP_TIMEOUT;
                break;
            }
            if (c->peer_window != 0 && in_flight != 0) { /* not merely a probe */
                tcp_congestion_timed_out(congestion, in_flight);
                c->recover = c->send_next;
            }
            c->duplicates = 0;
            timing = false;
            sent = acknowledged; /* go back: resend from the oldest byte */
        }
    }
    return result;
}

/* Offsets within one send_locked() are 32-bit sequence numbers apart. */
#define SEND_PIECE_MAX (1u << 30)

int tcp_send(int connection, const void *data, size_t size, uint64_t timeout_ms)
{
    net_lock();
    struct connection *c = get(connection);
    if (c == NULL || c->state != ESTABLISHED) {
        const int error = c != NULL && c->reset ? TCP_RESET : TCP_CLOSED;
        net_unlock();
        return error;
    }
    const uint8_t *bytes = data;
    int result = TCP_OK;
    for (size_t done = 0; done < size && result == TCP_OK;) {
        const size_t n = size - done < SEND_PIECE_MAX ? size - done : SEND_PIECE_MAX;
        result = send_locked(c, bytes + done, n, timeout_ms);
        done += n;
    }
    net_unlock();
    return result;
}

long tcp_receive(int connection, void *buffer, size_t size, uint64_t timeout_ms)
{
    net_lock();
    struct connection *c = get(connection);
    if (c == NULL) {
        net_unlock();
        return TCP_CLOSED;
    }
    if (!wait_until(c, readable, net_now_ms() + timeout_ms)) {
        net_unlock();
        return TCP_TIMEOUT;
    }
    if (c->count == 0) {
        const long result = c->reset ? TCP_RESET : 0;
        net_unlock();
        return result;
    }
    const bool window_was_small = window(c) < OUR_MSS;
    size_t n = c->count < size ? c->count : size;
    uint8_t *out = buffer;
    for (size_t i = 0; i < n; i++) {
        out[i] = c->buffer[(c->head + i) % BUFFER_SIZE];
    }
    c->head = (c->head + n) % BUFFER_SIZE;
    c->count -= n;
    /* Tell a peer that had to stop that there is room again. */
    if (window_was_small && window(c) >= OUR_MSS && c->state == ESTABLISHED) {
        send_segment(net_frame_out(), c, NET_TCP_ACK, c->send_next, 0);
    }
    net_unlock();
    return (long)n;
}

void tcp_close(int connection)
{
    net_lock();
    struct connection *c = get(connection);
    if (c == NULL) {
        net_unlock();
        return;
    }
    if (c->state == ESTABLISHED) {
        const uint32_t sequence = c->send_next;
        c->send_next++;
        c->state = CLOSED;
        const uint64_t until = net_now_ms() + 2000;
        bool acknowledged = false;
        while (!acknowledged && net_now_ms() < until) {
            send_segment(net_frame_out(), c, NET_TCP_FIN | NET_TCP_ACK, sequence, 0);
            const uint64_t resend = net_now_ms() + RETRANSMIT_MS;
            acknowledged = wait_until(c, all_acknowledged, resend < until ? resend : until);
        }
    }
    release(c);
    net_unlock();
}

const char *tcp_error_name(int error)
{
    switch (error) {
    case TCP_OK:
        return "no error";
    case TCP_TIMEOUT:
        return "timed out";
    case TCP_RESET:
        return "connection refused or reset";
    case TCP_NO_ROUTE:
        return "no route to the host";
    case TCP_NO_RESOURCES:
        return "too many connections";
    case TCP_NO_NETWORK:
        return "no network";
    case TCP_CLOSED:
        return "connection closed";
    case TCP_IN_USE:
        return "port already in use";
    }
    return "unknown error";
}
