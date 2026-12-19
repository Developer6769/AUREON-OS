/*
 * lib/byte_queue.c - A fixed-size queue of bytes. See byte_queue.h.
 */
#include "lib/byte_queue.h"

void byte_queue_init(struct byte_queue *q)
{
    q->head = 0;
    q->tail = 0;
}

size_t byte_queue_count(const struct byte_queue *q)
{
    return (uint32_t)(q->head - q->tail);
}

size_t byte_queue_space(const struct byte_queue *q)
{
    return BYTE_QUEUE_CAPACITY - byte_queue_count(q);
}

size_t byte_queue_push(struct byte_queue *q, const void *data, size_t size)
{
    const uint8_t *in = data;
    const size_t n = size < byte_queue_space(q) ? size : byte_queue_space(q);
    for (size_t i = 0; i < n; i++) {
        q->data[(q->head + i) & (BYTE_QUEUE_CAPACITY - 1)] = in[i];
    }
    q->head += (uint32_t)n;
    return n;
}

size_t byte_queue_pop(struct byte_queue *q, void *out, size_t size)
{
    uint8_t *o = out;
    const size_t n = size < byte_queue_count(q) ? size : byte_queue_count(q);
    for (size_t i = 0; i < n; i++) {
        o[i] = q->data[(q->tail + i) & (BYTE_QUEUE_CAPACITY - 1)];
    }
    q->tail += (uint32_t)n;
    return n;
}
