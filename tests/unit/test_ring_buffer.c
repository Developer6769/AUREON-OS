/*
 * tests/unit/test_ring_buffer.c - Host tests for lib/ring_buffer.h.
 */
#include "lib/ring_buffer.h"
#include "unit_test.h"

#include <pthread.h>

static void test_empty(void)
{
    struct ring_buffer ring;
    uint8_t byte = 0x5a;
    ring_buffer_init(&ring);

    CHECK_EQ(ring_buffer_is_empty(&ring), true);
    CHECK_EQ(ring_buffer_count(&ring), 0);
    CHECK_EQ(ring_buffer_get(&ring, &byte), false);
    CHECK_EQ(byte, 0x5a); /* untouched */
}

static void test_fifo_order(void)
{
    struct ring_buffer ring;
    uint8_t byte;
    ring_buffer_init(&ring);

    for (unsigned int i = 0; i < 10; i++) {
        CHECK_EQ(ring_buffer_put(&ring, (uint8_t)(i + 1)), true);
    }
    CHECK_EQ(ring_buffer_count(&ring), 10);
    for (unsigned int i = 0; i < 10; i++) {
        CHECK_EQ(ring_buffer_get(&ring, &byte), true);
        CHECK_EQ(byte, i + 1);
    }
    CHECK_EQ(ring_buffer_is_empty(&ring), true);
}

static void test_full_drops_new_bytes(void)
{
    struct ring_buffer ring;
    uint8_t byte;
    ring_buffer_init(&ring);

    for (unsigned int i = 0; i < RING_BUFFER_CAPACITY; i++) {
        CHECK_EQ(ring_buffer_put(&ring, (uint8_t)i), true);
    }
    CHECK_EQ(ring_buffer_count(&ring), RING_BUFFER_CAPACITY);
    CHECK_EQ(ring_buffer_put(&ring, 0xaa), false);
    CHECK_EQ(ring_buffer_put(&ring, 0xbb), false);
    CHECK_EQ(ring.dropped, 2);
    CHECK_EQ(ring_buffer_count(&ring), RING_BUFFER_CAPACITY);

    /* The queued bytes are intact, oldest first; the dropped ones are gone. */
    for (unsigned int i = 0; i < RING_BUFFER_CAPACITY; i++) {
        CHECK_EQ(ring_buffer_get(&ring, &byte), true);
        CHECK_EQ(byte, (uint8_t)i);
    }
    CHECK_EQ(ring_buffer_get(&ring, &byte), false);

    /* One slot free again: one put succeeds. */
    CHECK_EQ(ring_buffer_put(&ring, 0xcc), true);
    CHECK_EQ(ring_buffer_get(&ring, &byte), true);
    CHECK_EQ(byte, 0xcc);
}

static void test_counters_wrap(void)
{
    /* Start just below 2^32: the counters wrap in the middle of the run. */
    struct ring_buffer ring;
    uint8_t byte;
    ring_buffer_init(&ring);
    ring.head = 0xfffffff0u;
    ring.tail = 0xfffffff0u;

    for (unsigned int round = 0; round < 3; round++) {
        for (unsigned int i = 0; i < RING_BUFFER_CAPACITY; i++) {
            CHECK_EQ(ring_buffer_put(&ring, (uint8_t)(i ^ round)), true);
        }
        CHECK_EQ(ring_buffer_put(&ring, 0), false);
        for (unsigned int i = 0; i < RING_BUFFER_CAPACITY; i++) {
            CHECK_EQ(ring_buffer_get(&ring, &byte), true);
            CHECK_EQ(byte, (uint8_t)(i ^ round));
        }
        CHECK_EQ(ring_buffer_is_empty(&ring), true);
    }
    CHECK_EQ(ring.head < 0xfffffff0u, true); /* it did wrap */
}

static void test_interleaved(void)
{
    /* Put two, get one, many times: the queue fills gradually, in order. */
    struct ring_buffer ring;
    uint8_t byte;
    uint8_t next_put = 0;
    uint8_t next_get = 0;
    ring_buffer_init(&ring);

    for (unsigned int step = 0; step < RING_BUFFER_CAPACITY - 1; step++) {
        CHECK_EQ(ring_buffer_put(&ring, next_put++), true);
        CHECK_EQ(ring_buffer_put(&ring, next_put++), true);
        CHECK_EQ(ring_buffer_get(&ring, &byte), true);
        CHECK_EQ(byte, next_get++);
    }
    CHECK_EQ(ring_buffer_count(&ring), RING_BUFFER_CAPACITY - 1);
    CHECK_EQ(ring.dropped, 0);
}

/* A producer and a consumer on two real threads (two CPUs, as when a
 * program reads keys on an AP): every byte arrives, in order, none twice.
 * The producer retries a full queue, so nothing is dropped. */
#define THREADED_BYTES 2000000u

static struct ring_buffer shared;

static void *producer(void *argument)
{
    (void)argument;
    for (uint32_t i = 0; i < THREADED_BYTES;) {
        if (ring_buffer_put(&shared, (uint8_t)(i * 7 + (i >> 8)))) {
            i++;
        }
    }
    return NULL;
}

static void test_two_threads(void)
{
    ring_buffer_init(&shared);
    pthread_t thread;
    pthread_create(&thread, NULL, producer, NULL);
    uint32_t received = 0, wrong = 0;
    while (received < THREADED_BYTES) {
        uint8_t byte;
        if (ring_buffer_get(&shared, &byte)) {
            wrong += byte != (uint8_t)(received * 7 + (received >> 8));
            received++;
        }
    }
    pthread_join(thread, NULL);
    CHECK_EQ(received, THREADED_BYTES);
    CHECK_EQ(wrong, 0);
    CHECK_EQ(ring_buffer_is_empty(&shared), true);
}

int main(void)
{
    test_empty();
    test_fifo_order();
    test_full_drops_new_bytes();
    test_counters_wrap();
    test_interleaved();
    test_two_threads();
    UNIT_TEST_MAIN_END("ring_buffer");
}
