/*
 * lib/net/tcp_congestion.c - TCP congestion control. See tcp_congestion.h.
 */
#include "lib/net/tcp_congestion.h"

#define FIRST_SEGMENTS 10u        /* RFC 6928 */
#define WINDOW_MAX     (1u << 20) /* far above any window a peer can offer */
#define CLOCK_MS       10u        /* the timer's granularity */

static uint32_t half(const struct tcp_congestion *c, uint32_t in_flight)
{
    return in_flight / 2 > 2 * c->segment ? in_flight / 2 : 2 * c->segment;
}

void tcp_congestion_init(struct tcp_congestion *c, uint32_t segment)
{
    *c = (struct tcp_congestion){.segment = segment,
                                 .window = FIRST_SEGMENTS * segment,
                                 .threshold = WINDOW_MAX,
                                 .timeout_ms = TCP_RTO_FIRST_MS};
}

void tcp_congestion_acknowledged(struct tcp_congestion *c, uint32_t bytes)
{
    if (c->recovering) {
        return;
    }
    if (c->window < c->threshold) {
        c->window += bytes < 2 * c->segment ? bytes : 2 * c->segment;
    } else { /* about a segment more each round trip */
        const uint32_t more = (uint32_t)((uint64_t)c->segment * c->segment / c->window);
        c->window += more != 0 ? more : 1;
    }
    if (c->window > WINDOW_MAX) {
        c->window = WINDOW_MAX;
    }
}

void tcp_congestion_lost(struct tcp_congestion *c, uint32_t in_flight)
{
    c->threshold = half(c, in_flight);
    c->window = c->threshold;
    c->recovering = true;
}

void tcp_congestion_recovered(struct tcp_congestion *c)
{
    c->recovering = false;
}

void tcp_congestion_timed_out(struct tcp_congestion *c, uint32_t in_flight)
{
    c->threshold = half(c, in_flight);
    c->window = c->segment;
    c->recovering = false;
    c->timeout_ms = c->timeout_ms < TCP_RTO_MAX_MS / 2 ? 2 * c->timeout_ms : TCP_RTO_MAX_MS;
}

void tcp_congestion_round_trip(struct tcp_congestion *c, uint32_t ms)
{
    ms = ms < 60000u ? ms : 60000u;
    if (!c->measured) {
        c->measured = true;
        c->smoothed_8 = 8 * ms;
        c->variation_4 = 2 * ms;
    } else {
        const uint32_t smoothed = c->smoothed_8 / 8;
        const uint32_t error = ms > smoothed ? ms - smoothed : smoothed - ms;
        c->smoothed_8 = c->smoothed_8 - smoothed + ms;
        c->variation_4 = c->variation_4 - c->variation_4 / 4 + error;
    }
    const uint32_t margin = c->variation_4 > CLOCK_MS ? c->variation_4 : CLOCK_MS;
    const uint32_t timeout = c->smoothed_8 / 8 + margin;
    c->timeout_ms = timeout < TCP_RTO_MIN_MS   ? TCP_RTO_MIN_MS
                    : timeout > TCP_RTO_MAX_MS ? TCP_RTO_MAX_MS
                                               : timeout;
}
