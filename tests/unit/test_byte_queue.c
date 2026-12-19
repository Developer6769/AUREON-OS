/*
 * tests/unit/test_byte_queue.c - The pipes' byte queue (lib/byte_queue.c):
 * filling, draining, wrapping around the end and around 2^32, and a long
 * random run checked against a plain array.
 */
#include "lib/byte_queue.h"
#include "unit_test.h"

#include <stdlib.h>
#include <string.h>

int main(void)
{
    static struct byte_queue q;
    byte_queue_init(&q);
    CHECK_EQ(byte_queue_count(&q), 0);
    CHECK_EQ(byte_queue_space(&q), BYTE_QUEUE_CAPACITY);
    uint8_t out[8];
    CHECK_EQ(byte_queue_pop(&q, out, sizeof out), 0); /* empty */

    CHECK_EQ(byte_queue_push(&q, "hello", 5), 5);
    CHECK_EQ(byte_queue_count(&q), 5);
    CHECK_EQ(byte_queue_pop(&q, out, 3), 3);
    CHECK_EQ(memcmp(out, "hel", 3), 0);
    CHECK_EQ(byte_queue_pop(&q, out, 8), 2); /* only what waits */
    CHECK_EQ(memcmp(out, "lo", 2), 0);

    /* Full: the rest is refused, not overwritten. */
    static uint8_t big[BYTE_QUEUE_CAPACITY + 100];
    memset(big, 'x', sizeof big);
    CHECK_EQ(byte_queue_push(&q, big, sizeof big), BYTE_QUEUE_CAPACITY);
    CHECK_EQ(byte_queue_space(&q), 0);
    CHECK_EQ(byte_queue_push(&q, "y", 1), 0);

    /* Counters near 2^32 wrap without losing the count. */
    q.head = q.tail = 0xfffffffeu;
    CHECK_EQ(byte_queue_push(&q, "abcd", 4), 4);
    CHECK_EQ(byte_queue_count(&q), 4);
    CHECK_EQ(byte_queue_pop(&q, out, 4), 4);
    CHECK_EQ(memcmp(out, "abcd", 4), 0);

    /* A long random run against a model. */
    byte_queue_init(&q);
    static uint8_t model[1 << 20];
    size_t model_head = 0, model_tail = 0;
    srand(7);
    uint8_t next = 0, chunk[600];
    int mismatches = 0;
    for (int step = 0; step < 200000; step++) {
        const size_t n = (size_t)(rand() % 600);
        if (rand() % 2) {
            for (size_t i = 0; i < n; i++) {
                chunk[i] = next++;
            }
            const size_t pushed = byte_queue_push(&q, chunk, n);
            const size_t room = BYTE_QUEUE_CAPACITY - (model_head - model_tail);
            mismatches += pushed != (n < room ? n : room);
            for (size_t i = 0; i < pushed; i++) {
                model[(model_head++) % sizeof model] = chunk[i];
            }
            next = (uint8_t)(next - (n - pushed)); /* what was refused comes again */
        } else {
            const size_t popped = byte_queue_pop(&q, chunk, n);
            const size_t waiting = model_head - model_tail;
            mismatches += popped != (n < waiting ? n : waiting);
            for (size_t i = 0; i < popped; i++) {
                mismatches += chunk[i] != model[(model_tail++) % sizeof model];
            }
        }
    }
    CHECK_EQ(mismatches, 0);
    UNIT_TEST_MAIN_END("byte_queue");
}
