/*
 * tests/unit/test_spinlock.c - lib/spinlock.h with four real threads:
 * the counter a lock guards comes out exact, the atomics count exactly
 * without one, and try_acquire refuses a held lock.
 */
#include "lib/spinlock.h"
#include "unit_test.h"

#include <pthread.h>

#define THREADS 4
#define ROUNDS  200000

static struct spinlock lock = SPINLOCK_INIT("test");
static uint64_t guarded; /* plain: only the lock keeps it right */
static volatile uint32_t atomic_count;
static volatile uint32_t inside; /* threads inside the lock at once */
static volatile uint32_t overlaps;
static volatile uint32_t polls; /* waits that called the poll function */

static void count_poll(void)
{
    atomic_fetch_add_u32(&polls, 1);
}

static void *worker(void *argument)
{
    const bool polling = argument != NULL;
    for (int i = 0; i < ROUNDS; i++) {
        if (polling) {
            spinlock_acquire_polling(&lock, count_poll);
        } else {
            spinlock_acquire(&lock);
        }
        if (atomic_fetch_add_u32(&inside, 1) != 0) {
            atomic_fetch_add_u32(&overlaps, 1);
        }
        guarded++;
        atomic_fetch_add_u32(&inside, (uint32_t)-1);
        spinlock_release(&lock);
        atomic_fetch_add_u32(&atomic_count, 1);
    }
    return NULL;
}

int main(void)
{
    CHECK_EQ(spinlock_held(&lock), false);
    CHECK_EQ(spinlock_try_acquire(&lock), true);
    CHECK_EQ(spinlock_held(&lock), true);
    CHECK_EQ(spinlock_try_acquire(&lock), false); /* held */
    spinlock_release(&lock);
    CHECK_EQ(spinlock_held(&lock), false);

    pthread_t threads[THREADS];
    for (int i = 0; i < THREADS; i++) {
        /* Half wait polling, half plainly: both kinds share the turns. */
        pthread_create(&threads[i], NULL, worker, i % 2 == 0 ? (void *)1 : NULL);
    }
    for (int i = 0; i < THREADS; i++) {
        pthread_join(threads[i], NULL);
    }
    CHECK_EQ(guarded, (uint64_t)THREADS * ROUNDS);
    CHECK_EQ(atomic_count, (uint32_t)THREADS * ROUNDS);
    CHECK_EQ(overlaps, 0);
    CHECK_EQ(polls > 0, true); /* the polling threads waited, and polled */
    /* Every acquisition counted, under the lock; four threads did wait. */
    CHECK_EQ(lock.acquired, (uint64_t)THREADS * ROUNDS + 1);
    CHECK_EQ(lock.contended > 0 && lock.contended <= lock.acquired, true);
    CHECK_EQ(spinlock_held(&lock), false);

    uint32_t v = 5;
    CHECK_EQ(atomic_compare_exchange_u32(&v, 4, 9), false);
    CHECK_EQ(v, 5);
    CHECK_EQ(atomic_compare_exchange_u32(&v, 5, 9), true);
    CHECK_EQ(v, 9);
    UNIT_TEST_MAIN_END("spinlock");
}
