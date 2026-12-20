/*
 * arch/x86_64/spinlock.h - The kernel's way to take a lib/spinlock.h lock:
 * interrupts off on this CPU first, so an interrupt handler here never
 * waits for a lock its own CPU holds, then the lock, which keeps other
 * CPUs out. Locks do not nest on themselves: taking one this CPU already
 * holds panics with the lock's name instead of hanging. While it waits, a
 * CPU answers TLB shootdowns (smp_poll), since the holder may be waiting
 * for that answer with interrupts off.
 */
#ifndef AUREON_ARCH_SPINLOCK_H
#define AUREON_ARCH_SPINLOCK_H

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/smp.h"
#include "kernel/panic.h"
#include "lib/spinlock.h"

/* Take the lock with interrupts already off; they stay off. */
static inline void spin_lock_irqs_off(struct spinlock *lock)
{
    const uint32_t self = smp_cpu_index() + 1;
    if (atomic_load_u32(&lock->owner) == self) {
        panic(lock->name); /* held by this CPU: it would never come free */
    }
    spinlock_acquire_polling(lock, smp_poll);
    atomic_store_u32(&lock->owner, self);
}

/* Let go of it; interrupts stay off. */
static inline void spin_unlock_irqs_off(struct spinlock *lock)
{
    atomic_store_u32(&lock->owner, 0);
    spinlock_release(lock);
}

/* Take the lock; whether interrupts were on, for spin_unlock_irqrestore. */
/* Take `lock` if it is free; never waits. Interrupts must be off. */
static inline bool spin_trylock_irqs_off(struct spinlock *lock)
{
    if (!spinlock_try_acquire(lock)) {
        return false;
    }
    atomic_store_u32(&lock->owner, smp_cpu_index() + 1);
    return true;
}

static inline bool spin_lock_irqsave(struct spinlock *lock)
{
    const bool enabled = cpu_interrupts_save();
    spin_lock_irqs_off(lock);
    return enabled;
}

static inline void spin_unlock_irqrestore(struct spinlock *lock, bool enabled)
{
    spin_unlock_irqs_off(lock);
    cpu_interrupts_restore(enabled);
}

#endif /* AUREON_ARCH_SPINLOCK_H */
