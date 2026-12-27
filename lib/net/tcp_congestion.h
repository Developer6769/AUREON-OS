/*
 * lib/net/tcp_congestion.h - How much TCP may have in flight, and how long it
 * waits before it sends again: slow start, congestion avoidance and fast
 * retransmit (RFC 5681, with RFC 6582's recovery) and the retransmission
 * timeout from measured round trips (RFC 6298).
 *
 * Pure computation, also compiled into the host-side unit tests
 * (tests/unit/test_tcp_congestion.c). Sequence numbers stay in kernel/net/tcp.c.
 */
#ifndef AUREON_LIB_TCP_CONGESTION_H
#define AUREON_LIB_TCP_CONGESTION_H

#include <stdbool.h>
#include <stdint.h>

#define TCP_DUPLICATE_ACKS 3 /* this many mean a segment was lost */
#define TCP_RTO_FIRST_MS   1000u
/* Above the 200 ms for which some hosts hold back an acknowledgement. */
#define TCP_RTO_MIN_MS 300u
#define TCP_RTO_MAX_MS 4000u

struct tcp_congestion {
    uint32_t segment;     /* bytes in a full segment */
    uint32_t window;      /* bytes that may be in flight */
    uint32_t threshold;   /* slow start below it, congestion avoidance above */
    bool recovering;      /* a lost segment was sent again, not yet made up for */
    bool measured;        /* the two below hold something */
    uint32_t smoothed_8;  /* the round trip in ms, times 8 */
    uint32_t variation_4; /* how much it varies, times 4 */
    uint32_t timeout_ms;
};

void tcp_congestion_init(struct tcp_congestion *c, uint32_t segment);

/* `bytes` more were acknowledged: the window grows (not in recovery). */
void tcp_congestion_acknowledged(struct tcp_congestion *c, uint32_t bytes);

/* Duplicate acknowledgements tell of a loss, `in_flight` bytes being out:
 * half the window, until tcp_congestion_recovered(). */
void tcp_congestion_lost(struct tcp_congestion *c, uint32_t in_flight);
void tcp_congestion_recovered(struct tcp_congestion *c);

/* Nothing was acknowledged for timeout_ms: one segment at a time again,
 * and twice as long a wait. */
void tcp_congestion_timed_out(struct tcp_congestion *c, uint32_t in_flight);

/* A round trip of a segment sent only once took `ms`. */
void tcp_congestion_round_trip(struct tcp_congestion *c, uint32_t ms);

#endif /* AUREON_LIB_TCP_CONGESTION_H */
