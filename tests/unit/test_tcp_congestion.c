/*
 * tests/unit/test_tcp_congestion.c - Host tests for lib/net/tcp_congestion.c.
 */
#include "lib/net/tcp_congestion.h"

#include "unit_test.h"

int main(void)
{
    struct tcp_congestion c;
    tcp_congestion_init(&c, 1000);
    CHECK_EQ(c.window, 10000);
    CHECK_EQ(c.timeout_ms, TCP_RTO_FIRST_MS);

    /* Slow start: a window acknowledged segment by segment doubles it. */
    for (int i = 0; i < 10; i++) {
        tcp_congestion_acknowledged(&c, 1000);
    }
    CHECK_EQ(c.window, 20000);
    tcp_congestion_acknowledged(&c, 50000); /* one big step counts as two segments */
    CHECK_EQ(c.window, 22000);

    /* A loss halves it; it does not grow until made up for. */
    tcp_congestion_lost(&c, 20000);
    CHECK_EQ(c.window, 10000);
    CHECK_EQ(c.recovering, true);
    tcp_congestion_acknowledged(&c, 1000);
    CHECK_EQ(c.window, 10000);
    tcp_congestion_recovered(&c);

    /* Then about a segment more for each window acknowledged. */
    for (int i = 0; i < 10; i++) {
        tcp_congestion_acknowledged(&c, 1000);
    }
    CHECK_EQ(c.window > 10900 && c.window <= 11000, true);

    /* A timeout: one segment, twice the wait, up to the limit. */
    tcp_congestion_timed_out(&c, 3000);
    CHECK_EQ(c.window, 1000);
    CHECK_EQ(c.threshold, 2000); /* never under two segments */
    CHECK_EQ(c.timeout_ms, 2 * TCP_RTO_FIRST_MS);
    for (int i = 0; i < 40; i++) {
        tcp_congestion_timed_out(&c, 1000);
    }
    CHECK_EQ(c.timeout_ms, TCP_RTO_MAX_MS);

    /* Round trips: 400 ms, varying by half that at first; then steady. */
    tcp_congestion_round_trip(&c, 400);
    CHECK_EQ(c.timeout_ms, 1200);
    for (int i = 0; i < 100; i++) {
        tcp_congestion_round_trip(&c, 400);
    }
    CHECK_EQ(c.timeout_ms >= 410 && c.timeout_ms <= 420, true);
    for (int i = 0; i < 100; i++) {
        tcp_congestion_round_trip(&c, 0);
    }
    CHECK_EQ(c.timeout_ms, TCP_RTO_MIN_MS);
    tcp_congestion_round_trip(&c, UINT32_MAX);
    CHECK_EQ(c.timeout_ms, TCP_RTO_MAX_MS);

    /* The window has a limit. */
    tcp_congestion_init(&c, 1460);
    for (int i = 0; i < 100000; i++) {
        tcp_congestion_acknowledged(&c, 1460);
    }
    CHECK_EQ(c.window, 1u << 20);
    UNIT_TEST_MAIN_END("tcp_congestion");
}
