/*
 * kernel/sched/waitq.h - Wait queues: sleep until an event, without polling.
 *
 * A waiter registers on the queue, then checks its condition, then sleeps;
 * whoever makes the condition true makes it so first, then wakes the
 * queue. In code:
 *
 *     for (;;) {
 *         wait_prepare(&q);                     (1) listed, wake-up flag cleared
 *         if (condition || sched_exit_requested()) {
 *             break;                            (2) checked after (1)
 *         }
 *         wait_sleep(WAIT_FOREVER);             (3) unless woken since (1)
 *     }
 *     wait_finish(&q);
 *
 * No wake-up is lost: a waker that changed the condition before (2) is seen
 * by the check; one that changed it after (1) finds the waiter listed and
 * wakes it, and if it has not gone to sleep yet, its wake-up flag
 * (sched_wake()) makes (3) return at once. Wake-ups may be spurious (an
 * exit request, another queue, a full list), so the condition is always
 * checked again. A thread may wait on several queues: wait_prepare() each,
 * then check every condition.
 *
 * Locks: a queue's lock is a leaf. Wakers let go of it before calling
 * sched_wake() (which takes the thread table's lock), so a queue may be
 * woken from an interrupt handler or with any lock held, except the thread
 * table's lock or a run queue's lock.
 */
#ifndef AUREON_KERNEL_WAITQ_H
#define AUREON_KERNEL_WAITQ_H

#include "arch/x86_64/spinlock.h"
#include "lib/wait_list.h"

#include <stddef.h>
#include <stdint.h>

#define WAIT_FOREVER UINT64_MAX

struct wait_queue {
    struct spinlock lock; /* guards `waiting` */
    struct wait_list waiting;
};

#define WAIT_QUEUE_INIT(text)                                                                      \
    {                                                                                              \
        SPINLOCK_INIT(text), WAIT_LIST_INIT                                                        \
    }

void wait_queue_init(struct wait_queue *q, const char *name);

/* List the running thread on `q` and clear its wake-up flag. */
void wait_prepare(struct wait_queue *q);

/* Sleep up to `ticks` timer ticks (WAIT_FOREVER: no limit), unless woken
 * since wait_prepare(); also ended early by an exit request. */
void wait_sleep(uint64_t ticks);

/* Take the running thread off `q` (if a wake-up has not already). */
void wait_finish(struct wait_queue *q);

/* Wake everyone waiting on `q`; how many were listed. */
size_t wait_wake_all(struct wait_queue *q);

/* Wake the thread that waited longest (skipping any that ended); whether
 * one was woken. Only for waiters that never give up without taking the
 * event (an exit request, a time limit): otherwise use wait_wake_all(). */
bool wait_wake_one(struct wait_queue *q);

/* Woken by keyboard, mouse and serial port interrupts: something was
 * typed or moved. */
extern struct wait_queue input_wait;

/* Races on several CPUs (seeded): hand-offs, producers and consumers, a
 * killed waiter. Panics if a wake-up is lost. */
void waitq_self_test(uint64_t seed);

#endif
