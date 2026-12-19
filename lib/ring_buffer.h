/*
 * lib/ring_buffer.h - A fixed-size byte queue for one producer and one
 * consumer.
 *
 * Built for passing bytes from an interrupt handler (the producer) to the
 * code it interrupts (the consumer) on one CPU, without locks:
 *
 *   - only the producer writes `head`, only the consumer writes `tail`;
 *   - both are free-running counters, so `head - tail` is the number of
 *     bytes queued even after they wrap around 2^32;
 *   - the capacity is a power of two, so the slot is `counter & (capacity -
 *     1)`;
 *   - the producer stores the byte before advancing `head` (a release
 *     store), and the consumer loads `head` (an acquire load) before
 *     reading the byte, then advances `tail` the same way: the queue stays
 *     consistent whether the two sides run on one CPU (an interrupt and
 *     the code it interrupts) or on two. Several consumers need a lock
 *     around ring_buffer_get (the keyboard's readers take one).
 *
 * When the queue is full, new bytes are dropped and counted: a slow reader
 * loses the latest keys, never corrupts the queue.
 *
 * Pure computation with no hardware access, also compiled into the host-side
 * unit tests (tests/unit/test_ring_buffer.c).
 */
#ifndef AUREON_LIB_RING_BUFFER_H
#define AUREON_LIB_RING_BUFFER_H

#include <stdbool.h>
#include <stdint.h>

#define RING_BUFFER_CAPACITY 256u

_Static_assert((RING_BUFFER_CAPACITY & (RING_BUFFER_CAPACITY - 1)) == 0,
               "the capacity must be a power of two");

struct ring_buffer {
    uint8_t data[RING_BUFFER_CAPACITY];
    volatile uint32_t head;    /* written by the producer only */
    volatile uint32_t tail;    /* written by the consumer only */
    volatile uint32_t dropped; /* bytes lost to a full queue, by the producer */
};

static inline void ring_buffer_init(struct ring_buffer *ring)
{
    ring->head = 0;
    ring->tail = 0;
    ring->dropped = 0;
}

static inline uint32_t ring_buffer_count(const struct ring_buffer *ring)
{
    return ring->head - ring->tail;
}

static inline bool ring_buffer_is_empty(const struct ring_buffer *ring)
{
    return ring_buffer_count(ring) == 0;
}

/* Producer: queue `byte`. Returns false, and counts it, if the queue is
 * full. */
static inline bool ring_buffer_put(struct ring_buffer *ring, uint8_t byte)
{
    const uint32_t head = ring->head;
    if (head - __atomic_load_n(&ring->tail, __ATOMIC_ACQUIRE) >= RING_BUFFER_CAPACITY) {
        ring->dropped = ring->dropped + 1;
        return false;
    }
    ring->data[head & (RING_BUFFER_CAPACITY - 1)] = byte;
    __atomic_store_n(&ring->head, head + 1, __ATOMIC_RELEASE); /* after the byte */
    return true;
}

/* Consumer: take the oldest byte into `*byte`. Returns false if empty. */
static inline bool ring_buffer_get(struct ring_buffer *ring, uint8_t *byte)
{
    const uint32_t tail = ring->tail;
    if (__atomic_load_n(&ring->head, __ATOMIC_ACQUIRE) == tail) {
        return false;
    }
    *byte = ring->data[tail & (RING_BUFFER_CAPACITY - 1)];
    __atomic_store_n(&ring->tail, tail + 1, __ATOMIC_RELEASE); /* after the read */
    return true;
}

#endif /* AUREON_LIB_RING_BUFFER_H */
