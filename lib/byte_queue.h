/*
 * lib/byte_queue.h - A fixed-size queue of bytes, for pipes: whole runs of
 * bytes in and out, as many as fit or as many as there are.
 *
 * Not safe against interrupts by itself: the caller keeps one thread at a
 * time in it (kernel/process/pipe.c turns interrupts off). Pure computation, also
 * compiled into the host-side unit tests (tests/unit/test_byte_queue.c).
 */
#ifndef AUREON_LIB_BYTE_QUEUE_H
#define AUREON_LIB_BYTE_QUEUE_H

#include <stddef.h>
#include <stdint.h>

#define BYTE_QUEUE_CAPACITY 4096u

_Static_assert((BYTE_QUEUE_CAPACITY & (BYTE_QUEUE_CAPACITY - 1)) == 0,
               "the capacity must be a power of two");

struct byte_queue {
    uint8_t data[BYTE_QUEUE_CAPACITY];
    uint32_t head; /* bytes ever pushed, wrapping */
    uint32_t tail; /* bytes ever popped, wrapping */
};

void byte_queue_init(struct byte_queue *q);

/* Bytes waiting, and room left. */
size_t byte_queue_count(const struct byte_queue *q);
size_t byte_queue_space(const struct byte_queue *q);

/* Add up to `size` bytes (as many as fit); how many were added. */
size_t byte_queue_push(struct byte_queue *q, const void *data, size_t size);

/* Take up to `size` bytes (as many as wait); how many were taken. */
size_t byte_queue_pop(struct byte_queue *q, void *out, size_t size);

#endif /* AUREON_LIB_BYTE_QUEUE_H */
