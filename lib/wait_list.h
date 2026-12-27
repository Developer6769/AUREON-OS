/*
 * lib/wait_list.h - The threads waiting on a wait queue, by id, oldest
 * first (kernel/sched/waitq.c keeps one behind each queue's lock).
 *
 * Ids, not pointers: a thread that ended while listed (killed by force)
 * leaves only a number behind, and waking a number that no longer names a
 * thread does nothing. A list holds as many ids as there can be threads;
 * when stale ids fill it, the queue wakes everyone listed (a spurious wake-
 * up, which every waiter must tolerate) and starts again.
 *
 * Pure computation with no hardware access, also compiled into the host-side
 * unit tests (tests/unit/test_wait_list.c).
 */
#ifndef AUREON_LIB_WAIT_LIST_H
#define AUREON_LIB_WAIT_LIST_H

#include <stdbool.h>
#include <stdint.h>

#define WAIT_LIST_CAPACITY 64u /* SCHED_MAX_THREADS */

struct wait_list {
    uint32_t ids[WAIT_LIST_CAPACITY]; /* ids[0] waited longest */
    uint32_t count;
};

#define WAIT_LIST_INIT                                                                             \
    {                                                                                              \
        {0}, 0                                                                                     \
    }

static inline bool wait_list_contains(const struct wait_list *l, uint32_t id)
{
    for (uint32_t i = 0; i < l->count; i++) {
        if (l->ids[i] == id) {
            return true;
        }
    }
    return false;
}

/* Add `id` at the end; true if it is listed now (already was, or added),
 * false if the list is full. */
static inline bool wait_list_add(struct wait_list *l, uint32_t id)
{
    if (wait_list_contains(l, id)) {
        return true;
    }
    if (l->count == WAIT_LIST_CAPACITY) {
        return false;
    }
    l->ids[l->count++] = id;
    return true;
}

/* Take `id` out, keeping the others' order; whether it was listed. */
static inline bool wait_list_remove(struct wait_list *l, uint32_t id)
{
    for (uint32_t i = 0; i < l->count; i++) {
        if (l->ids[i] == id) {
            for (uint32_t j = i + 1; j < l->count; j++) {
                l->ids[j - 1] = l->ids[j];
            }
            l->count--;
            return true;
        }
    }
    return false;
}

/* Take the one that waited longest; false if none waits. */
static inline bool wait_list_take_first(struct wait_list *l, uint32_t *id)
{
    if (l->count == 0) {
        return false;
    }
    *id = l->ids[0];
    wait_list_remove(l, *id);
    return true;
}

/* Take everyone, oldest first, into `out`; how many. */
static inline uint32_t wait_list_take_all(struct wait_list *l, uint32_t out[WAIT_LIST_CAPACITY])
{
    const uint32_t n = l->count;
    for (uint32_t i = 0; i < n; i++) {
        out[i] = l->ids[i];
    }
    l->count = 0;
    return n;
}

#endif
