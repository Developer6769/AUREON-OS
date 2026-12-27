/*
 * kernel/process/pipe.h - Pipes: a byte queue between programs, with a count of
 * the descriptors open on each end.
 *
 * A read waits while the pipe is empty and a writer is left; with none
 * left it returns 0, the end. A write waits while the pipe is full and a
 * reader is left; with none left it fails (PIPE_BROKEN). The pipe is freed
 * when the last descriptor on either end is closed. One CPU: interrupts
 * off around each change.
 */
#ifndef AUREON_KERNEL_PIPE_H
#define AUREON_KERNEL_PIPE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PIPE_BROKEN  (-1) /* write: no reader left */
#define PIPE_STOPPED (-2) /* the caller was asked to end while it waited */

struct pipe;
struct wait_queue;

/* A new pipe with one reader and one writer, or NULL. */
struct pipe *pipe_create(void);

/* Another descriptor on an end, and one closed. */
void pipe_hold(struct pipe *p, bool writer);
void pipe_release(struct pipe *p, bool writer);

/* Up to `size` bytes into `buffer` (kernel memory): waits for at least
 * one; 0 at the end. */
int64_t pipe_read(struct pipe *p, void *buffer, size_t size);

/* All `size` bytes, waiting for room as needed; `size`, or what was
 * written before the last reader left, or PIPE_BROKEN if nothing was. */
int64_t pipe_write(struct pipe *p, const void *data, size_t size);

/* A byte without waiting: true and *byte if one waits; else false, with
 * *end telling whether no writer is left. */
bool pipe_poll(struct pipe *p, uint8_t *byte, bool *end);

/* Whether a read would not wait: bytes, or the end. */
bool pipe_readable(struct pipe *p);
/* Whether a byte can be written without waiting (or fail at once). */
bool pipe_writable(struct pipe *p);

/* To wait for pipe_readable() on several pipes at once: kernel/sched/waitq.h. */
struct wait_queue *pipe_read_queue(struct pipe *p);

/* Pipes in use, for the self-test and leak checks. */
size_t pipe_count(void);

/* Exercise pipes at boot (two threads, a writer leaving, a reader
 * leaving) and print a line; panics otherwise. */
void pipe_self_test(void);

/* Readers and writers asleep when the other side closes, and three of each
 * on several CPUs; panics on a lost wake-up or byte. */
void pipe_race_test(uint64_t seed);

#endif /* AUREON_KERNEL_PIPE_H */
