/*
 * lib/spinlock.h - Atomics and a spinlock, from the compiler's __atomic
 * builtins (LOCK-prefixed instructions on x86-64).
 *
 * The lock itself knows nothing of interrupts: the kernel's wrappers
 * (arch/x86_64/spinlock.h) turn them off on the CPU that holds it, so an
 * interrupt handler on that CPU can never wait for it. Pure code, also
 * compiled into the host-side unit tests, where real threads contend for
 * it (tests/unit/test_spinlock.c).
 */
#ifndef AUREON_LIB_SPINLOCK_H
#define AUREON_LIB_SPINLOCK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ---- Atomics: sequentially consistent, the simplest to reason about ---- */

static inline uint32_t atomic_load_u32(const volatile uint32_t *p)
{
    return __atomic_load_n(p, __ATOMIC_SEQ_CST);
}

static inline void atomic_store_u32(volatile uint32_t *p, uint32_t v)
{
    __atomic_store_n(p, v, __ATOMIC_SEQ_CST);
}

/* The value before adding. */
static inline uint32_t atomic_fetch_add_u32(volatile uint32_t *p, uint32_t v)
{
    return __atomic_fetch_add(p, v, __ATOMIC_SEQ_CST);
}

static inline uint64_t atomic_fetch_add_u64(volatile uint64_t *p, uint64_t v)
{
    return __atomic_fetch_add(p, v, __ATOMIC_SEQ_CST);
}

/* If *p is `expected`, make it `desired`; whether it was. */
static inline bool atomic_compare_exchange_u32(volatile uint32_t *p, uint32_t expected,
                                               uint32_t desired)
{
    return __atomic_compare_exchange_n(p, &expected, desired, false, __ATOMIC_SEQ_CST,
                                       __ATOMIC_SEQ_CST);
}

/* ---- The lock ------------------------------------------------------------ */

/* A ticket lock: threads get the lock in the order they asked for it, so
 * none waits for ever behind the others. */
struct spinlock {
    volatile uint32_t next;    /* the ticket the next asker gets */
    volatile uint32_t serving; /* the ticket that holds the lock */
    volatile uint32_t owner;   /* the kernel's: the holder's CPU index + 1, 0 if free */
    const char *name;          /* for panic messages */
    /* Statistics, changed only by the holder: */
    uint64_t acquired;  /* times taken */
    uint64_t contended; /* times the taker had to wait */
};

#define SPINLOCK_INIT(text)                                                                        \
    {                                                                                              \
        0, 0, 0, (text), 0, 0                                                                      \
    }

/* Take the lock in turn, calling `poll` (if not NULL) while waiting: the
 * kernel answers other CPUs' requests there (TLB shootdowns), which they
 * may be waiting on while they hold this lock. */
/*
 * Take `lock`, calling poll() (if not NULL) while waiting. If clock is not
 * NULL and the wait lasts more than `limit` units of clock(), too_long()
 * is called, once: the kernel panics there (a wait that long is a
 * deadlock, or a CPU stuck holding the lock); if it returns, the wait goes
 * on. A ticket, once taken, cannot be given back.
 */
static inline void spinlock_acquire_watched(struct spinlock *lock, void (*poll)(void),
                                            uint64_t (*clock)(void), uint64_t limit,
                                            void (*too_long)(const struct spinlock *lock))
{
    const uint32_t ticket = atomic_fetch_add_u32(&lock->next, 1);
    bool waited = false;
    uint64_t start = 0;
    uint32_t spins = 0;
    while (__atomic_load_n(&lock->serving, __ATOMIC_ACQUIRE) != ticket) {
        if (!waited) {
            waited = true;
            start = clock != NULL ? clock() : 0;
        }
        if (poll != NULL) {
            poll();
        }
#if defined(__x86_64__)
        __asm__ volatile("pause");
#endif
        if (clock != NULL && ++spins % 1024 == 0 && clock() - start > limit) {
            clock = NULL;
            too_long(lock);
        }
    }
    lock->acquired++;
    lock->contended += waited ? 1 : 0;
}

static inline void spinlock_acquire_polling(struct spinlock *lock, void (*poll)(void))
{
    spinlock_acquire_watched(lock, poll, NULL, 0, NULL);
}

static inline void spinlock_acquire(struct spinlock *lock)
{
    spinlock_acquire_polling(lock, NULL);
}

/* Take it only if free; whether it was taken. */
static inline bool spinlock_try_acquire(struct spinlock *lock)
{
    const uint32_t serving = __atomic_load_n(&lock->serving, __ATOMIC_ACQUIRE);
    if (!atomic_compare_exchange_u32(&lock->next, serving, serving + 1)) {
        return false;
    }
    lock->acquired++;
    return true;
}

static inline void spinlock_release(struct spinlock *lock)
{
    __atomic_store_n(&lock->serving, lock->serving + 1, __ATOMIC_RELEASE);
}

static inline bool spinlock_held(const struct spinlock *lock)
{
    return atomic_load_u32(&lock->next) != atomic_load_u32(&lock->serving);
}

#endif /* AUREON_LIB_SPINLOCK_H */
