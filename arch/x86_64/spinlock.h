/*
 * arch/x86_64/spinlock.h - The kernel's way to take a lib/spinlock.h lock:
 * interrupts off on this CPU first, so an interrupt handler here never
 * waits for a lock its own CPU holds, then the lock, which keeps other
 * CPUs out. Locks do not nest on themselves.
 */
#ifndef AUREON_ARCH_SPINLOCK_H
#define AUREON_ARCH_SPINLOCK_H

#include "arch/x86_64/cpu.h"
#include "kernel/panic.h"
#include "lib/spinlock.h"

/* Take the lock; whether interrupts were on, for spin_unlock_irqrestore. */
static inline bool spin_lock_irqsave(struct spinlock *lock)
{
    const bool enabled = cpu_interrupts_save();
    /* shortcut: with one CPU and interrupts off, a held lock is held by
     * this CPU and would never come free: say which rather than hang. Drop
     * this check when application processors start (P2.3). */
    if (spinlock_held(lock)) {
        panic(lock->name);
    }
    spinlock_acquire(lock);
    return enabled;
}

static inline void spin_unlock_irqrestore(struct spinlock *lock, bool enabled)
{
    spinlock_release(lock);
    cpu_interrupts_restore(enabled);
}

#endif /* AUREON_ARCH_SPINLOCK_H */
