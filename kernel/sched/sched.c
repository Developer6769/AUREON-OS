/*
 * kernel/sched/sched.c - Kernel threads, and a round-robin run queue on every CPU
 * with work stealing. See sched.h, docs/smp/SMP_DESIGN.md and
 * docs/smp/SMP_MILESTONE_2.md.
 */
#include "kernel/sched/sched.h"

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/paging.h"
#include "arch/x86_64/smp.h"
#include "arch/x86_64/spinlock.h"
#include "arch/x86_64/tss.h"
#include "drivers/timer/pit.h"
#include "kernel/panic.h"
#include "kernel/sched/waitq.h"
#include "kernel/ui/console.h"
#include "lib/format.h"
#include "lib/string.h"
#include "mm/kheap.h"
#include "mm/pmm.h"
#include "mm/vmm.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define STACK_PAGES 4          /* 16 KiB */
#define IDLE_ID     UINT32_MAX /* never a real thread's id */
#define ANY_CPU     (-1)

/* A thread's FPU and SSE registers, in FXSAVE's layout. */
struct fpu_state {
    uint8_t bytes[512];
} __attribute__((aligned(16)));

struct thread {
    struct fpu_state fpu; /* saved while not running */
    enum sched_state state;
    uint32_t id;
    uint32_t uid; /* the user it runs as; 0: root */
    char name[SCHED_NAME_MAX + 1];
    uint64_t rsp;       /* saved while not running */
    uint64_t stack;     /* bottom, from vmm_alloc_pages(); 0 for thread 0 and APs' idle */
    uint64_t wake_tick; /* while sleeping */
    uint64_t space;     /* user address space (PML4), or 0: the kernel's */
    uint64_t ticks;
    uint32_t on_cpu;                 /* CPU index + 1 while running there; 0: not running */
    uint32_t cpu;                    /* home: the run queue it is on; it runs only there */
    uint64_t ready_tsc;              /* TSC when it last became ready (for the latency) */
    int cpu_allowed;                 /* the one CPU it may run on, or ANY_CPU */
    bool exit_requested;             /* end at the next return to user mode */
    unsigned int locks_held;         /* mutexes it holds */
    const struct mutex *waiting_for; /* while blocked */
    bool killed;                     /* the exit was asked by sched_kill() */
    bool wake_pending;       /* woken while not sleeping: the next sched_sleep_unless_woken()
                              * returns at once (its home's lock guards it) */
    uint64_t kill_deadline;  /* killed kernel thread: forced to end after this tick */
    void (*release)(void *); /* frees what it owns if forced to end, or NULL */
    void *release_argument;
};

/*
 * One per CPU: its run queue, the threads whose home it is. Its lock guards
 * their state, on_cpu and wake_tick, and their home; a thread changes home
 * only while ready and not running, with both queues' locks held. The rest
 * is changed by this CPU only (need_switch also set by others to wake it).
 */
struct cpu_sched {
    struct spinlock lock; /* held across context_switch(), like sched_lock was */
    struct thread *current;
    struct thread idle; /* runs when nothing else may: halts until an interrupt */
    unsigned int quantum_left;
    volatile bool need_switch;
    volatile bool active; /* takes threads */
    size_t cursor;        /* its round-robin search goes on after this slot */
    uint64_t switches_in; /* threads other than idle switched to */
    uint64_t busy_ticks;  /* timer ticks with a thread other than idle running */
    uint64_t idle_ticks;  /* timer ticks spent idle */
    uint64_t steals;      /* ready threads taken from other CPUs' queues */
    uint64_t latency_count, latency_total, latency_max; /* ready to running, TSC cycles */
    uint64_t timed_wakeups; /* sleeps ended by their time, not by sched_wake() */
};

void context_switch(uint64_t *save_rsp, uint64_t new_rsp);
void context_switch_start(void);
__attribute__((noreturn)) void sched_thread_start(void (*entry)(void *), void *argument);

static struct thread threads[SCHED_MAX_THREADS];
static struct cpu_sched cpus[SMP_CPU_MAX];
static uint32_t next_id;
static uint32_t ending_uid; /* a user sched_end_user() is ending, or 0 */
static volatile uint64_t switches;
static bool initialized;
static uint64_t tsc_at_init, ticks_at_init; /* to turn TSC cycles into time */

/*
 * Locks. sched_lock guards the thread table: taking and freeing slots, ids,
 * names, kill and exit requests, release hooks. mutexes_lock guards every
 * mutex's state and which threads are blocked on one. A run queue's lock
 * (struct cpu_sched) guards its threads' scheduling state, and is held
 * across context_switch(): the thread that takes it to switch away is not
 * the one that lets go of it, which is the thread switched to (when it
 * returns from its own schedule(), or in sched_thread_start() the first
 * time), on the same CPU. So a thread switched away from cannot be picked,
 * stolen, woken or freed before its registers are saved.
 *
 * Order: process table, sched_lock, mutexes_lock, one run queue (a second
 * only by try-lock, when stealing), heap, vmm, pmm.
 */
static struct spinlock sched_lock = SPINLOCK_INIT("sched: lock taken twice on one CPU");
static struct spinlock mutexes_lock = SPINLOCK_INIT("sched: mutex lock taken twice on one CPU");

static void schedule(void);

/* This CPU's scheduler state; interrupts must be off. */
static struct cpu_sched *this_cpu(void)
{
    return &cpus[smp_cpu_index()];
}

/* This CPU's run queue lock, taken or let go; interrupts must be off. The
 * one let go after schedule() is that of the CPU the thread is on now. */
static void lock_own(void)
{
    spin_lock_irqs_off(&this_cpu()->lock);
}

static void unlock_own(void)
{
    spin_unlock_irqs_off(&this_cpu()->lock);
}

/* Lock the run queue of `t`'s home, which may change until it is held;
 * interrupts must be off, and this CPU must not hold its own. */
static struct spinlock *lock_home(const struct thread *t)
{
    for (;;) {
        const uint32_t home = __atomic_load_n(&t->cpu, __ATOMIC_ACQUIRE);
        spin_lock_irqs_off(&cpus[home].lock);
        if (t->cpu == home) {
            return &cpus[home].lock;
        }
        spin_unlock_irqs_off(&cpus[home].lock);
    }
}

/* The thread running this code, or NULL before sched_init(). Interrupts are
 * off while it is read, so the thread cannot move to another CPU between
 * finding the CPU and reading its current thread. */
static struct thread *running(void)
{
    const bool enabled = cpu_interrupts_save();
    struct thread *t = this_cpu()->current;
    cpu_interrupts_restore(enabled);
    return t;
}

__attribute__((noreturn)) static void panic_mutex(const char *what, const struct mutex *m)
{
    console_write("[sched] mutex ");
    console_write(m->name != NULL ? m->name : "(unnamed)");
    console_write(" in thread ");
    console_write(running()->name);
    console_write("\n");
    panic(what);
}

static void set_name(struct thread *t, const char *name)
{
    size_t i = 0;
    for (; name[i] != '\0' && i < SCHED_NAME_MAX; i++) {
        t->name[i] = name[i];
    }
    t->name[i] = '\0';
}

/* A stack whose first context_switch() pops six registers and returns to
 * context_switch_start, which calls entry(argument) with RSP 16-byte
 * aligned. False if there is no memory for it. */
static bool make_stack(struct thread *t, void (*entry)(void *argument), void *argument)
{
    const uint64_t stack = vmm_alloc_pages(STACK_PAGES);
    if (stack == 0) {
        return false;
    }
    uint64_t *top = (uint64_t *)(stack + STACK_PAGES * 0x1000ull);
    uint64_t *sp = top - 3;
    *sp = (uint64_t)(uintptr_t)context_switch_start;
    *--sp = 0;                             /* rbp */
    *--sp = 0;                             /* rbx */
    *--sp = (uint64_t)(uintptr_t)entry;    /* r12 */
    *--sp = (uint64_t)(uintptr_t)argument; /* r13 */
    *--sp = 0;                             /* r14 */
    *--sp = 0;                             /* r15 */
    t->rsp = (uint64_t)(uintptr_t)sp;
    t->stack = stack;
    return true;
}

static void idle_loop(void *argument)
{
    (void)argument;
    for (;;) {
        cpu_enable_interrupts_and_wait(); /* a tick or an IPI ends the wait */
    }
}

/* The registers a thread starts with: x87 control word 0x037F and MXCSR
 * 0x1F80 (every exception masked, round to nearest), all else zero, so a
 * new program never finds another's values. */
static void fpu_reset(struct thread *t)
{
    memset(t->fpu.bytes, 0, sizeof t->fpu.bytes);
    t->fpu.bytes[0] = 0x7f; /* FCW */
    t->fpu.bytes[1] = 0x03;
    t->fpu.bytes[24] = 0x80; /* MXCSR */
    t->fpu.bytes[25] = 0x1f;
}

/* CPU `cpu`'s idle thread, running (or about to run) there. */
static void init_idle(struct thread *t, unsigned int cpu)
{
    fpu_reset(t);
    char name[SCHED_NAME_MAX + 1] = "idle";
    char number[FORMAT_DEC_U64_BUFFER_SIZE];
    format_dec_u64(number, sizeof number, cpu);
    for (size_t i = 0; number[i] != '\0' && 4 + i < SCHED_NAME_MAX; i++) {
        name[4 + i] = number[i];
        name[5 + i] = '\0';
    }
    set_name(t, name);
    t->ready_tsc = cpu_read_tsc();
    t->state = SCHED_READY;
    t->id = IDLE_ID;
    t->cpu_allowed = (int)cpu;
}

void sched_init(const char *name)
{
    for (unsigned int i = 0; i < SMP_CPU_MAX; i++) {
        cpus[i].lock =
            (struct spinlock)SPINLOCK_INIT("sched: run queue lock taken twice on one CPU");
    }
    struct thread *t = &threads[0];
    t->state = SCHED_READY;
    t->id = next_id++;
    set_name(t, name);
    /* Its waits halt for interrupts that go to the boot CPU only. */
    t->cpu_allowed = 0;
    t->cpu = 0;
    t->on_cpu = 1;
    struct cpu_sched *c = &cpus[0];
    init_idle(&c->idle, 0);
    if (!make_stack(&c->idle, idle_loop, NULL)) {
        panic("sched_init: no memory for the idle thread's stack");
    }
    c->current = t;
    c->quantum_left = SCHED_QUANTUM_TICKS;
    c->active = true;
    tsc_at_init = cpu_read_tsc();
    ticks_at_init = pit_ticks();
    initialized = true;
}

void sched_run_this_cpu(void)
{
    cpu_disable_interrupts();
    lock_own();
    const unsigned int cpu = smp_cpu_index();
    struct cpu_sched *c = &cpus[cpu];
    if (!initialized || c->active) {
        panic("sched_run_this_cpu: called before sched_init(), or twice");
    }
    /* The code running now becomes the idle thread: its stack is the CPU's
     * own (smp.c), and its registers are saved when it is switched away. */
    init_idle(&c->idle, cpu);
    c->idle.on_cpu = cpu + 1;
    c->current = &c->idle;
    c->quantum_left = SCHED_QUANTUM_TICKS;
    c->need_switch = true; /* look for work at once */
    c->active = true;
    unlock_own();
    idle_loop(NULL);
    __builtin_unreachable(); /* idle_loop() never returns */
}

unsigned int sched_active_cpus(void)
{
    unsigned int count = 0;
    for (unsigned int i = 0; i < SMP_CPU_MAX; i++) {
        count += cpus[i].active ? 1 : 0;
    }
    return count;
}

bool sched_cpu_stats(unsigned int cpu, struct sched_cpu_stats *out)
{
    if (cpu >= SMP_CPU_MAX || !cpus[cpu].active) {
        return false;
    }
    out->switches_in = cpus[cpu].switches_in;
    out->busy_ticks = cpus[cpu].busy_ticks;
    out->idle_ticks = cpus[cpu].idle_ticks;
    out->steals = cpus[cpu].steals;
    out->latency_count = cpus[cpu].latency_count;
    out->timed_wakeups = cpus[cpu].timed_wakeups;
    out->latency_total_us = sched_cycles_to_us(cpus[cpu].latency_total);
    out->latency_max_us = sched_cycles_to_us(cpus[cpu].latency_max);
    out->lock_taken = cpus[cpu].lock.acquired;
    out->lock_waited = cpus[cpu].lock.contended;
    out->queued = 0;
    for (size_t i = 0; i < SCHED_MAX_THREADS; i++) {
        const struct thread *t = &threads[i];
        out->queued += t->cpu == cpu && t->state == SCHED_READY && t->on_cpu == 0 ? 1 : 0;
    }
    return true;
}

uint64_t sched_cycles_to_us(uint64_t cycles)
{
    /* The TSC's rate, measured against the clock since sched_init(). */
    const uint64_t ms = (pit_ticks() - ticks_at_init) * 10;
    const uint64_t per_ms = ms != 0 ? (cpu_read_tsc() - tsc_at_init) / ms : 0;
    return per_ms != 0 ? cycles * 1000 / per_ms : 0;
}

void sched_lock_stats(uint64_t *acquired, uint64_t *contended)
{
    *acquired = sched_lock.acquired;
    *contended = sched_lock.contended;
}

/*
 * With sched_lock held (interrupts off): free the stacks of threads that
 * exited and run on no CPU, first ending killed kernel threads whose grace
 * period is over (they hold no mutex; their release hook frees what they
 * own). A thread's run queue lock shows that it has switched away for good.
 */
/* Set when reap() may have work: a thread ended, or a kernel thread was
 * killed. sched_sleep() takes sched_lock to reap only then (measured: the
 * lock was waited for at 41% of its takings on 8 CPUs when every sleep
 * reaped; docs/smp/SCHEDULER_BENCHMARKS.md). */
static volatile uint32_t reap_wanted;

/* Woken whenever a thread ends (sched_wait_end()). A thread ended by force
 * in reap() is announced by free_reaped(), outside sched_lock. */
static struct wait_queue ended_queue = WAIT_QUEUE_INIT("sched: ended_queue lock taken twice");
static volatile uint32_t ended_by_reap;

/* What reap() took from dead threads, freed by free_reaped() after
 * sched_lock is let go: freeing a stack sends a TLB shootdown and waits for
 * every CPU, too long to hold the table's lock (measured). Under sched_lock. */
#define REAPED_MAX (2 * SCHED_MAX_THREADS)
static struct {
    uint64_t space, stack;
} reaped[REAPED_MAX];
static size_t reaped_count;

static void reap(void)
{
    __atomic_store_n(&reap_wanted, 0, __ATOMIC_SEQ_CST); /* set again by what it leaves */
    const uint64_t now = pit_ticks();
    for (size_t i = 1; i < SCHED_MAX_THREADS; i++) {
        struct thread *t = &threads[i];
        if (t->killed && t->space == 0 && t->state != SCHED_UNUSED && t->state != SCHED_DEAD) {
            __atomic_store_n(&reap_wanted, 1, __ATOMIC_RELAXED); /* not ended yet */
        }
        if (t->killed && t->space == 0 && t->locks_held == 0 && now >= t->kill_deadline &&
            (t->state == SCHED_READY || t->state == SCHED_SLEEPING)) {
            struct spinlock *home = lock_home(t);
            /* All of it again: until its queue was locked it could run, and
             * take a mutex that nobody would then ever unlock. */
            const bool end = t->on_cpu == 0 && t->locks_held == 0 &&
                             (t->state == SCHED_READY || t->state == SCHED_SLEEPING);
            if (end) {
                t->state = SCHED_DEAD;
                __atomic_store_n(&ended_by_reap, 1, __ATOMIC_SEQ_CST);
            }
            spin_unlock_irqs_off(home);
            void (*release)(void *) = t->release;
            if (end && release != NULL) {
                t->release = NULL;
                release(t->release_argument);
            }
        }
        if (t->state != SCHED_DEAD) { /* once dead, only reap() changes it */
            continue;
        }
        struct spinlock *home = lock_home(t);
        const bool gone = t->on_cpu == 0;
        spin_unlock_irqs_off(home);
        if (!gone || reaped_count == REAPED_MAX) {
            __atomic_store_n(&reap_wanted, 1, __ATOMIC_RELAXED); /* next time */
        } else {
            reaped[reaped_count].space = t->space;
            reaped[reaped_count].stack = t->stack;
            reaped_count++;
            t->space = 0;
            t->stack = 0;
            t->state = SCHED_UNUSED; /* the slot may be reused at once */
        }
    }
}

/* Free the stacks and address spaces reap() took; sched_lock not held. */
static void free_reaped(void)
{
    if (__atomic_exchange_n(&ended_by_reap, 0, __ATOMIC_SEQ_CST) != 0) {
        wait_wake_all(&ended_queue);
    }
    for (;;) {
        const bool enabled = spin_lock_irqsave(&sched_lock);
        const bool any = reaped_count > 0;
        uint64_t space = 0, stack = 0;
        if (any) {
            reaped_count--;
            space = reaped[reaped_count].space;
            stack = reaped[reaped_count].stack;
        }
        spin_unlock_irqrestore(&sched_lock, enabled);
        if (!any) {
            return;
        }
        vmm_space_destroy(space);
        vmm_free_pages(stack, STACK_PAGES);
    }
}

/* Wake the sleepers of CPU `cpu` whose time has come; its lock held. */
static void wake_sleepers(unsigned int cpu)
{
    const uint64_t now = pit_ticks();
    for (size_t i = 0; i < SCHED_MAX_THREADS; i++) {
        struct thread *t = &threads[i];
        if (t->cpu == cpu && t->state == SCHED_SLEEPING && now >= t->wake_tick) {
            t->ready_tsc = cpu_read_tsc();
            t->state = SCHED_READY;
            cpus[cpu].timed_wakeups++;
        }
    }
}

static bool allowed_on(const struct thread *t, unsigned int cpu)
{
    return t->cpu_allowed == ANY_CPU || (unsigned int)t->cpu_allowed == cpu;
}

/*
 * `t` became ready: if a CPU that may run it is idle, have it look now
 * (an IPI ends its halt). True if one was told. A lost IPI only delays the
 * thread: an idle CPU also looks at each of its timer ticks.
 */
static bool kick(const struct thread *t)
{
    const unsigned int self = smp_cpu_index();
    for (unsigned int n = 0; n < SMP_CPU_MAX; n++) {
        const unsigned int i = (t->cpu + n) % SMP_CPU_MAX; /* its home first: no steal */
        struct cpu_sched *c = &cpus[i];
        if (!c->active || __atomic_load_n(&c->current, __ATOMIC_RELAXED) != &c->idle ||
            !allowed_on(t, i)) {
            continue;
        }
        c->need_switch = true;
        if (i != self) {
            smp_wake(i);
        }
        return true;
    }
    return false;
}

/* Ready threads on CPU `from`'s queue that CPU `to` may run, sleepers due
 * included. Read without `from`'s lock: a hint. */
static unsigned int stealable(unsigned int from, unsigned int to, uint64_t now)
{
    unsigned int count = 0;
    for (size_t i = 0; i < SCHED_MAX_THREADS; i++) {
        const struct thread *t = &threads[i];
        if (__atomic_load_n(&t->cpu, __ATOMIC_RELAXED) != from || !allowed_on(t, to)) {
            continue;
        }
        const enum sched_state state = __atomic_load_n(&t->state, __ATOMIC_RELAXED);
        count += (state == SCHED_READY && __atomic_load_n(&t->on_cpu, __ATOMIC_RELAXED) == 0) ||
                         (state == SCHED_SLEEPING &&
                          now >= __atomic_load_n(&t->wake_tick, __ATOMIC_RELAXED))
                     ? 1
                     : 0;
    }
    return count;
}

/*
 * Work stealing: CPU `cpu`, its own queue empty and its lock held, takes a
 * ready thread from the other queue with the most it may run. Only by
 * try-lock, so it never waits while holding its own: if the lock is busy
 * (that CPU is switching, or stealing too), it gives up, and its next tick
 * looks again. Pinned threads are never taken: allowed_on().
 */
static struct thread *steal(unsigned int cpu)
{
    const uint64_t now = pit_ticks();
    unsigned int victim = cpu;
    unsigned int most = 0;
    for (unsigned int i = 0; i < SMP_CPU_MAX; i++) {
        const unsigned int count = i != cpu && cpus[i].active ? stealable(i, cpu, now) : 0;
        if (count > most) {
            most = count;
            victim = i;
        }
    }
    if (most == 0 || !spin_trylock_irqs_off(&cpus[victim].lock)) {
        return NULL;
    }
    wake_sleepers(victim);
    struct thread *taken = NULL;
    for (size_t i = 0; i < SCHED_MAX_THREADS && taken == NULL; i++) {
        struct thread *t = &threads[i];
        if (t->cpu == victim && t->state == SCHED_READY && t->on_cpu == 0 && allowed_on(t, cpu)) {
            __atomic_store_n(&t->cpu, cpu, __ATOMIC_RELEASE);
            taken = t;
        }
    }
    spin_unlock_irqs_off(&cpus[victim].lock);
    if (taken != NULL) {
        cpus[cpu].steals++;
    }
    return taken;
}

/* The next thread CPU `cpu` runs, its lock held: a ready one from its own
 * queue after the last one picked; else the current one if it still may
 * run; else one stolen from another queue; else the idle thread. */
static struct thread *pick_next(struct cpu_sched *c, unsigned int cpu)
{
    wake_sleepers(cpu);
    for (size_t step = 1; step <= SCHED_MAX_THREADS; step++) {
        struct thread *t = &threads[(c->cursor + step) % SCHED_MAX_THREADS];
        if (t->cpu == cpu && t->state == SCHED_READY && (t->on_cpu == 0 || t == c->current)) {
            return t;
        }
    }
    struct thread *stolen = steal(cpu);
    return stolen != NULL ? stolen : &c->idle;
}

/* The CPU a new thread that may run anywhere starts on: the active one
 * with the fewest threads ready or running there. */
static unsigned int least_loaded(void)
{
    unsigned int best = 0;
    unsigned int best_load = UINT32_MAX;
    for (unsigned int cpu = 0; cpu < SMP_CPU_MAX; cpu++) {
        if (!cpus[cpu].active) {
            continue;
        }
        unsigned int load = 0;
        for (size_t i = 0; i < SCHED_MAX_THREADS; i++) {
            load += threads[i].cpu == cpu && threads[i].state == SCHED_READY ? 1 : 0;
        }
        if (load < best_load) {
            best = cpu;
            best_load = load;
        }
    }
    return best;
}

/*
 * Switch this CPU to the next thread; with its run queue lock held (so
 * interrupts off). Always switches at once, to the idle thread if nothing else may
 * run: a thread that sleeps or exits never waits on its own stack, which
 * another CPU may free as soon as the lock is let go.
 */
static void schedule(void)
{
    const unsigned int cpu = smp_cpu_index();
    struct cpu_sched *c = &cpus[cpu];
    struct thread *next = pick_next(c, cpu);
    c->quantum_left = SCHED_QUANTUM_TICKS;
    c->need_switch = false;
    if (next == c->current) {
        return;
    }
    const uint64_t now = cpu_read_tsc();
    if (next != &c->idle) {
        c->cursor = (size_t)(next - threads);
        c->switches_in++;
        const uint64_t waited = now - next->ready_tsc;
        c->latency_count++;
        c->latency_total += waited;
        c->latency_max = waited > c->latency_max ? waited : c->latency_max;
    }
    struct thread *previous = c->current;
    previous->on_cpu = 0;
    next->on_cpu = cpu + 1;
    __atomic_store_n(&c->current, next, __ATOMIC_RELAXED);
    __atomic_fetch_add(&switches, 1, __ATOMIC_RELAXED);
    if (previous->state == SCHED_READY && previous != &c->idle) {
        previous->ready_tsc = now;
        kick(previous); /* preempted: an idle CPU may take it at once */
    }
    /* A user thread enters the kernel on its own kernel stack (this CPU's
     * TSS), and runs in its own address space. */
    if (next->stack != 0) {
        tss_set_kernel_stack(next->stack + STACK_PAGES * 0x1000ull);
    }
    vmm_space_switch(next->space);
    /* The kernel never touches these registers, so they are still the
     * thread's (a program's) here. */
    __asm__ volatile("fxsave64 %0" : "=m"(previous->fpu));
    __asm__ volatile("fxrstor64 %0" : : "m"(next->fpu));
    context_switch(&previous->rsp, next->rsp);
    /* Back in `previous`, some time later, perhaps on another CPU. */
}

__attribute__((noreturn)) void sched_thread_start(void (*entry)(void *), void *argument)
{
    unlock_own(); /* taken by the thread that switched here */
    cpu_enable_interrupts();
    entry(argument);
    sched_exit();
}

static struct thread *spawn_locked(uint64_t space, const char *name, void (*entry)(void *argument),
                                   void *argument, int cpu_allowed);

uint32_t sched_spawn(const char *name, void (*entry)(void *argument), void *argument)
{
    return sched_spawn_in(0, name, entry, argument);
}

uint32_t sched_spawn_on(unsigned int cpu, const char *name, void (*entry)(void *argument),
                        void *argument)
{
    if (cpu >= SMP_CPU_MAX) {
        return 0;
    }
    const bool enabled = spin_lock_irqsave(&sched_lock);
    const struct thread *t = spawn_locked(0, name, entry, argument, (int)cpu);
    const uint32_t id = t != NULL ? t->id : 0;
    spin_unlock_irqrestore(&sched_lock, enabled);
    free_reaped();
    return id;
}

uint32_t sched_spawn_owned(const char *name, void (*entry)(void *argument), void *argument,
                           void (*release)(void *argument))
{
    const bool enabled = spin_lock_irqsave(&sched_lock);
    struct thread *t = spawn_locked(0, name, entry, argument, ANY_CPU);
    if (t != NULL) {
        t->release = release;
        t->release_argument = argument;
    }
    const uint32_t id = t != NULL ? t->id : 0;
    spin_unlock_irqrestore(&sched_lock, enabled);
    free_reaped();
    return id;
}

uint32_t sched_spawn_in(uint64_t space, const char *name, void (*entry)(void *argument),
                        void *argument)
{
    const bool enabled = spin_lock_irqsave(&sched_lock);
    const struct thread *t = spawn_locked(space, name, entry, argument, ANY_CPU);
    const uint32_t id = t != NULL ? t->id : 0;
    spin_unlock_irqrestore(&sched_lock, enabled);
    free_reaped();
    return id;
}

/* A new ready thread, or NULL (no free slot, or no memory for a stack). */
static struct thread *spawn_locked(uint64_t space, const char *name, void (*entry)(void *argument),
                                   void *argument, int cpu_allowed)
{
    reap();
    const uint32_t uid = running()->uid;
    if (uid != 0 && uid == ending_uid) {
        return NULL; /* its user is leaving: see sched_end_user() */
    }
    struct thread *t = NULL;
    unsigned int theirs = 0;
    for (size_t i = 1; i < SCHED_MAX_THREADS; i++) {
        if (threads[i].state != SCHED_UNUSED) {
            theirs += threads[i].state != SCHED_DEAD && threads[i].uid == uid;
        } else if (t == NULL) {
            t = &threads[i];
        }
    }
    if (uid != 0 && theirs >= SCHED_USER_THREADS) {
        return NULL;
    }
    if (t == NULL || !make_stack(t, entry, argument)) {
        return NULL;
    }
    t->space = space;
    t->id = next_id++;
    t->uid = uid;
    t->ticks = 0;
    t->on_cpu = 0;
    t->cpu_allowed = cpu_allowed;
    t->cpu = cpu_allowed != ANY_CPU ? (uint32_t)cpu_allowed : least_loaded();
    t->exit_requested = false; /* the slot may be a stopped thread's */
    t->locks_held = 0;
    t->waiting_for = NULL;
    t->killed = false;
    t->kill_deadline = 0;
    t->release = NULL;
    t->release_argument = NULL;
    t->wake_pending = false;
    fpu_reset(t);
    set_name(t, name);
    struct spinlock *home = lock_home(t);
    t->ready_tsc = cpu_read_tsc();
    t->state = SCHED_READY;
    spin_unlock_irqs_off(home);
    kick(t);
    return t;
}

void sched_yield(void)
{
    const bool enabled = cpu_interrupts_save();
    lock_own();
    schedule();
    unlock_own();
    cpu_interrupts_restore(enabled);
}

/* Interrupts off. */
static void reap_if_wanted(void)
{
    if (__atomic_load_n(&reap_wanted, __ATOMIC_SEQ_CST) != 0) {
        spin_lock_irqs_off(&sched_lock);
        reap(); /* free ended threads soon, not only at the next spawn */
        spin_unlock_irqs_off(&sched_lock);
        free_reaped();
    }
}

/* The tick `ticks` from now, or UINT64_MAX if that is past it. */
static uint64_t deadline_after(uint64_t ticks)
{
    const uint64_t now = pit_ticks();
    return ticks > UINT64_MAX - now ? UINT64_MAX : now + ticks;
}

void sched_wait_prepare(void)
{
    const bool enabled = cpu_interrupts_save();
    lock_own();
    this_cpu()->current->wake_pending = false;
    unlock_own();
    cpu_interrupts_restore(enabled);
}

void sched_sleep_unless_woken(uint64_t ticks)
{
    const bool enabled = cpu_interrupts_save();
    reap_if_wanted();
    lock_own();
    struct thread *self = this_cpu()->current;
    if (!self->wake_pending) {
        self->wake_tick = deadline_after(ticks);
        self->state = SCHED_SLEEPING;
        schedule();
    }
    self->wake_pending = false;
    unlock_own();
    cpu_interrupts_restore(enabled);
}

void sched_sleep(uint64_t ticks)
{
    const bool enabled = cpu_interrupts_save();
    reap_if_wanted();
    lock_own();
    struct thread *self = this_cpu()->current;
    /* Asked to end while awake: ask_to_end() left the request in
     * wake_pending, and this sleep (SYS_SLEEP takes any length) would hide
     * it. A user program ends only on its way back to user mode. */
    if (self->exit_requested && self->wake_pending) {
        self->wake_pending = false;
        unlock_own();
        cpu_interrupts_restore(enabled);
        return;
    }
    self->wake_tick = deadline_after(ticks); /* no wrap-around: SYS_SLEEP takes any length */
    self->state = SCHED_SLEEPING;
    schedule();
    unlock_own();
    cpu_interrupts_restore(enabled);
}

__attribute__((noreturn)) void sched_exit(void)
{
    cpu_disable_interrupts();
    lock_own(); /* never let go: the next thread does */
    struct thread *self = this_cpu()->current;
    if (self == &threads[0] || self->id == IDLE_ID) {
        panic("sched_exit: thread 0 and the idle threads cannot exit");
    }
    if (self->locks_held != 0) {
        panic("sched_exit: the thread holds a mutex");
    }
    self->release = NULL; /* ended by itself: it freed what it owns */
    self->state = SCHED_DEAD;
    __atomic_store_n(&reap_wanted, 1, __ATOMIC_SEQ_CST);
    /* Announce the end. Interrupts stay off, so nothing switches it out;
     * dead, it is never picked, and reap() frees its stack only once it is
     * off the CPU. */
    unlock_own();
    wait_wake_all(&ended_queue);
    lock_own();
    schedule();
    panic("sched_exit: a dead thread ran again");
}

static struct thread *find(uint32_t id)
{
    for (size_t i = 0; i < SCHED_MAX_THREADS; i++) {
        if (threads[i].state != SCHED_UNUSED && threads[i].state != SCHED_DEAD &&
            threads[i].id == id) {
            return &threads[i];
        }
    }
    return NULL;
}

/* Ask `t` to end. A sleeper that holds no lock is woken to notice; one
 * that holds a lock may be waiting for a device, so it sleeps on. */
static void ask_to_end(struct thread *t)
{
    t->exit_requested = true;
    struct spinlock *home = lock_home(t);
    if (t->state == SCHED_SLEEPING && t->locks_held == 0) {
        t->wake_tick = 0;
    } else if (t->state != SCHED_SLEEPING) {
        t->wake_pending = true; /* about to wait: it must not sleep */
    }
    spin_unlock_irqs_off(home);
}

bool sched_wake(uint32_t id)
{
    const bool enabled = spin_lock_irqsave(&sched_lock);
    struct thread *t = find(id);
    if (t != NULL) {
        struct spinlock *home = lock_home(t);
        const bool woken = t->state == SCHED_SLEEPING;
        if (woken) {
            t->ready_tsc = cpu_read_tsc();
            t->state = SCHED_READY;
        } else {
            t->wake_pending = true; /* not asleep yet: it will not go */
        }
        spin_unlock_irqs_off(home);
        if (woken && !kick(t)) {
            this_cpu()->need_switch = true; /* let it run at the end of this interrupt */
        }
    }
    spin_unlock_irqrestore(&sched_lock, enabled);
    return t != NULL;
}

/* sched_lock held; `t` is not running on this CPU. */
static void kill_locked(struct thread *t)
{
    if (!t->killed) { /* a second kill does not extend the grace period */
        t->kill_deadline = pit_ticks() + SCHED_KILL_GRACE_TICKS;
    }
    t->killed = true;
    __atomic_store_n(&reap_wanted, 1, __ATOMIC_SEQ_CST);
    /* A user program ends at its next return to user mode (see
     * syscall_dispatch() and irq_dispatch()), on whichever CPU it runs.
     * A kernel thread ends when it lets go of its last mutex
     * (mutex_unlock()), or by itself once it sees
     * sched_exit_requested(), freeing what it holds; one that does
     * neither within the grace period is ended by reap(), and its
     * release hook frees what it owns. */
    ask_to_end(t);
}

bool sched_kill(uint32_t id)
{
    const bool enabled = spin_lock_irqsave(&sched_lock);
    const struct thread *self = this_cpu()->current;
    struct thread *t = find(id);
    const bool found =
        t != NULL && t != &threads[0] && t != self && (self->uid == 0 || self->uid == t->uid);
    if (found) {
        kill_locked(t);
    }
    spin_unlock_irqrestore(&sched_lock, enabled);
    return found;
}

uint32_t sched_current_uid(void)
{
    return running()->uid;
}

void sched_set_current_uid(uint32_t uid)
{
    running()->uid = uid;
}

void sched_end_user(uint32_t uid)
{
    for (bool left = true; left;) {
        left = false;
        const bool enabled = spin_lock_irqsave(&sched_lock);
        ending_uid = uid;
        for (size_t i = 1; i < SCHED_MAX_THREADS; i++) {
            struct thread *t = &threads[i];
            if (t->state != SCHED_UNUSED && t->state != SCHED_DEAD && t->uid == uid &&
                t != this_cpu()->current) {
                kill_locked(t);
                left = true;
            }
        }
        if (!left) {
            ending_uid = 0;
        }
        spin_unlock_irqrestore(&sched_lock, enabled);
        if (left) {
            sched_sleep(1);
        }
    }
}

/* ---- Mutexes ------------------------------------------------------------ */

void mutex_lock(struct mutex *m)
{
    const bool enabled = spin_lock_irqsave(&mutexes_lock);
    struct thread *self = initialized ? this_cpu()->current : NULL;
    if (self == NULL) {
        m->locked = true; /* before sched_init(): nothing else runs */
        spin_unlock_irqrestore(&mutexes_lock, enabled);
        return;
    }
    if (m->locked && m->owner == self->id) {
        panic_mutex("mutex_lock: already held by this thread", m);
    }
    while (m->locked) {
        /* Blocked under both locks, then switched away under the queue's
         * alone: mutex_unlock() takes that one to wake it, so it cannot
         * be made ready before its registers are saved. */
        lock_own();
        self->state = SCHED_BLOCKED;
        self->waiting_for = m;
        spin_unlock_irqs_off(&mutexes_lock);
        schedule();
        unlock_own();
        spin_lock_irqs_off(&mutexes_lock);
    }
    m->locked = true;
    m->owner = self->id;
    self->locks_held++;
    spin_unlock_irqrestore(&mutexes_lock, enabled);
}

void mutex_unlock(struct mutex *m)
{
    const bool enabled = spin_lock_irqsave(&mutexes_lock);
    struct thread *self = initialized ? this_cpu()->current : NULL;
    if (self == NULL) {
        m->locked = false;
        spin_unlock_irqrestore(&mutexes_lock, enabled);
        return;
    }
    if (!m->locked || m->owner != self->id) {
        panic_mutex("mutex_unlock: not held by this thread", m);
    }
    m->locked = false;
    m->owner = 0;
    self->locks_held--;
    /* Wake every waiter: each looks again, and one takes it. A thread is
     * blocked, or stops being, only under mutexes_lock. */
    for (size_t i = 0; i < SCHED_MAX_THREADS; i++) {
        struct thread *t = &threads[i];
        if (t->state == SCHED_BLOCKED && t->waiting_for == m) {
            struct spinlock *home = lock_home(t);
            t->ready_tsc = cpu_read_tsc();
            t->state = SCHED_READY;
            t->waiting_for = NULL;
            spin_unlock_irqs_off(home);
            kick(t);
        }
    }
    /* A kernel thread asked to end goes once it holds nothing. */
    const bool end =
        self->locks_held == 0 && self->exit_requested && self->space == 0 && self != &threads[0];
    spin_unlock_irqrestore(&mutexes_lock, enabled);
    if (end) {
        sched_exit();
    }
}

bool sched_alive(uint32_t id)
{
    const bool enabled = spin_lock_irqsave(&sched_lock);
    const bool alive = find(id) != NULL;
    spin_unlock_irqrestore(&sched_lock, enabled);
    return alive;
}

uint32_t sched_current_id(void)
{
    return running()->id;
}

uint64_t sched_current_space(void)
{
    return running()->space;
}

const char *sched_current_name(void)
{
    return running()->name;
}

void sched_request_exit(uint32_t id)
{
    const bool enabled = spin_lock_irqsave(&sched_lock);
    struct thread *t = find(id);
    if (t != NULL && t != &threads[0]) {
        ask_to_end(t);
    }
    spin_unlock_irqrestore(&sched_lock, enabled);
}

bool sched_exit_requested(void)
{
    const struct thread *self = running();
    return self != NULL && self->exit_requested;
}

bool sched_current_killed(void)
{
    const struct thread *self = running();
    return self != NULL && self->killed;
}

bool sched_wait_end(uint32_t id, uint64_t ticks)
{
    const uint64_t start = pit_ticks();
    for (;;) {
        wait_prepare(&ended_queue);
        const bool ended = !sched_alive(id);
        const uint64_t waited = pit_ticks() - start;
        if (ended || waited >= ticks || sched_exit_requested()) {
            wait_finish(&ended_queue);
            return ended;
        }
        wait_sleep(ticks == WAIT_FOREVER ? WAIT_FOREVER : ticks - waited);
    }
}

void sched_wait_also_ended(void)
{
    wait_prepare(&ended_queue);
}

void sched_wait_also_ended_finish(void)
{
    wait_finish(&ended_queue);
}

void sched_wait(uint32_t id)
{
    while (!sched_wait_end(id, WAIT_FOREVER)) {
        sched_sleep(1); /* asked to end, yet waiting on: poll */
    }
}

size_t sched_list(struct sched_info *out, size_t max)
{
    const bool enabled = spin_lock_irqsave(&sched_lock);
    size_t count = 0;
    for (size_t i = 0; i < SCHED_MAX_THREADS && count < max; i++) {
        const struct thread *t = &threads[i];
        if (t->state == SCHED_UNUSED || t->state == SCHED_DEAD) {
            continue;
        }
        struct sched_info *info = &out[count++];
        info->id = t->id;
        for (size_t j = 0; j <= SCHED_NAME_MAX; j++) {
            info->name[j] = t->name[j];
        }
        info->state = t->state;
        info->current = t->on_cpu != 0;
        info->ticks = t->ticks;
    }
    /* Slots are reused, so sort by id. */
    for (size_t i = 1; i < count; i++) {
        for (size_t j = i; j > 0 && out[j - 1].id > out[j].id; j--) {
            const struct sched_info swap = out[j];
            out[j] = out[j - 1];
            out[j - 1] = swap;
        }
    }
    spin_unlock_irqrestore(&sched_lock, enabled);
    return count;
}

/*
 * Whether CPU `cpu` may find work: a ready thread running nowhere that may
 * run there, or a sleeper whose time has come. Read without sched_lock, so
 * it may be wrong for an instant: a false yes costs one schedule(), and a
 * false no is put right at the next tick (or sooner by the IPI that
 * kick() sends when a thread becomes ready).
 */
static bool work_visible(unsigned int cpu)
{
    const uint64_t now = pit_ticks();
    for (size_t i = 0; i < SCHED_MAX_THREADS; i++) {
        const struct thread *t = &threads[i];
        const enum sched_state state = __atomic_load_n(&t->state, __ATOMIC_RELAXED);
        if (state == SCHED_READY && __atomic_load_n(&t->on_cpu, __ATOMIC_RELAXED) == 0 &&
            allowed_on(t, cpu)) {
            return true;
        }
        if (state == SCHED_SLEEPING && allowed_on(t, cpu) &&
            now >= __atomic_load_n(&t->wake_tick, __ATOMIC_RELAXED)) {
            return true;
        }
    }
    return false;
}

/* From the timer's interrupt, interrupts off. Takes no lock: everything
 * it changes belongs to this CPU, and only this CPU changes `current`. */
void sched_tick(void)
{
    if (!initialized) {
        return;
    }
    const unsigned int cpu = smp_cpu_index();
    struct cpu_sched *c = &cpus[cpu];
    if (c->active) {
        c->current->ticks++;
        if (c->current == &c->idle) {
            c->idle_ticks++;
            if (work_visible(cpu)) {
                c->need_switch = true;
            }
        } else {
            c->busy_ticks++;
            if (c->quantum_left > 0) {
                c->quantum_left--;
            }
            if (c->quantum_left == 0) {
                c->need_switch = true;
            }
        }
    }
}

void sched_irq_exit(void)
{
    if (!initialized) {
        return;
    }
    /* Only this CPU clears need_switch; another (kick()) sets it and then
     * sends an IPI, whose own interrupt exit sees it. */
    const struct cpu_sched *c = this_cpu();
    if (!c->active || !c->need_switch) {
        return;
    }
    lock_own(); /* interrupts are off: an interrupt's end */
    if (c->need_switch) {
        schedule();
    }
    unlock_own();
}

uint64_t sched_switch_count(void)
{
    return switches;
}

/* The self-test's threads: count up, sleeping now and then, and exit. */
static volatile uint64_t test_counts[2];

static void test_thread(void *argument)
{
    volatile uint64_t *count = argument;
    for (int i = 0; i < 3; i++) {
        (*count)++;
        sched_sleep(1);
    }
    /* Busy, so only preemption lets the other threads run. */
    const uint64_t until = pit_ticks() + 2 * SCHED_QUANTUM_TICKS;
    while (pit_ticks() < until) {
        cpu_pause();
    }
    (*count)++;
}

/* The self-test's lock holder: it must end when it lets go, not before. */
static struct mutex test_mutex = MUTEX_INIT("test");
static volatile int holder_stage;

static void lock_holder(void *argument)
{
    (void)argument;
    mutex_lock(&test_mutex);
    holder_stage = 1;
    sched_sleep(5);
    holder_stage = 2;
    mutex_unlock(&test_mutex); /* asked to end meanwhile: ends here */
    holder_stage = 3;
}

/* Killing a thread that holds a lock waits until it lets go of it. */
static void kill_self_test(void)
{
    const uint32_t id = sched_spawn("test-lock", lock_holder, NULL);
    if (id == 0) {
        panic("sched self-test: cannot start the lock holder");
    }
    while (holder_stage == 0) {
        sched_sleep(1);
    }
    if (!sched_kill(id) || !sched_alive(id)) {
        panic("sched self-test: a thread holding a lock was ended at once");
    }
    /* Wait for the mutex: blocked until the holder lets go (and ends). */
    mutex_lock(&test_mutex);
    if (holder_stage != 2) {
        panic("sched self-test: the mutex was taken while held");
    }
    mutex_unlock(&test_mutex);
    const uint64_t deadline = pit_ticks() + 100;
    while (sched_alive(id) && pit_ticks() < deadline) {
        sched_sleep(1);
    }
    if (sched_alive(id)) {
        panic("sched self-test: a killed lock holder did not end when it let go");
    }
}

/* Asked to end while it runs, then it sleeps long: the request must not
 * be lost in between (a program's SYS_SLEEP). */
static volatile int late_stage;

static void late_sleeper(void *argument)
{
    (void)argument;
    late_stage = 1;
    while (late_stage != 2) {
        cpu_pause(); /* awake when the request comes */
    }
    sched_sleep(1000000); /* about 3 hours */
}

static void late_sleep_test(void)
{
    const uint32_t id = sched_spawn("test-late", late_sleeper, NULL);
    if (id == 0) {
        panic("sched self-test: cannot start the late sleeper");
    }
    while (late_stage != 1) {
        sched_sleep(1);
    }
    sched_request_exit(id);
    late_stage = 2;
    const uint64_t deadline = pit_ticks() + 100;
    while (sched_alive(id) && pit_ticks() < deadline) {
        sched_sleep(1);
    }
    if (sched_alive(id)) {
        panic("sched self-test: a thread asked to end before it slept kept sleeping");
    }
}

/* A thread that holds heap memory and frees it once asked to end. */
static void polite_holder(void *argument)
{
    (void)argument;
    void *block = kmalloc(4096);
    if (block == NULL) {
        return;
    }
    while (!sched_exit_requested()) {
        sched_sleep(1);
    }
    kfree(block);
}

/* A thread that never looks: only the forced end stops it. */
static void stubborn_holder(void *argument)
{
    (void)argument;
    for (;;) {
        sched_sleep(1);
    }
}

static unsigned int releases;

static void count_release(void *argument)
{
    releases++;
    kfree(argument);
}

static bool wait_ended(uint32_t id, uint64_t ticks)
{
    const uint64_t deadline = pit_ticks() + ticks;
    while (sched_alive(id) && pit_ticks() < deadline) {
        sched_sleep(1);
    }
    return !sched_alive(id);
}

/* Killing a kernel thread that holds heap memory frees it: by itself when
 * it looks, by its release hook when it does not; never both. */
static void kill_frees_test(void)
{
    const size_t before = kheap_stats().allocation_count;
    const uint32_t polite = sched_spawn_owned("test-polite", polite_holder, NULL, count_release);
    if (polite == 0) {
        panic("sched self-test: cannot start the polite holder");
    }
    sched_sleep(3);
    if (!sched_kill(polite) || !wait_ended(polite, SCHED_KILL_GRACE_TICKS / 2)) {
        panic("sched self-test: a killed thread that looks did not end by itself");
    }
    void *owned = kmalloc(64);
    const uint32_t stubborn =
        owned == NULL ? 0
                      : sched_spawn_owned("test-stubborn", stubborn_holder, owned, count_release);
    if (stubborn == 0) {
        panic("sched self-test: cannot start the stubborn holder");
    }
    sched_sleep(3);
    if (!sched_kill(stubborn) || !sched_kill(stubborn) || !sched_alive(stubborn)) {
        panic("sched self-test: a killed thread was ended before its grace period");
    }
    if (!wait_ended(stubborn, SCHED_KILL_GRACE_TICKS * 2)) {
        panic("sched self-test: a killed thread was not ended after its grace period");
    }
    const bool enabled = spin_lock_irqsave(&sched_lock);
    reap();
    spin_unlock_irqrestore(&sched_lock, enabled);
    free_reaped();
    if (releases != 1) {
        panic("sched self-test: the release hook ran the wrong number of times");
    }
    if (kheap_stats().allocation_count != before) {
        panic("sched self-test: a killed thread's heap memory was not freed");
    }
}

void sched_self_test(void)
{
    const uint64_t switches_before = switches;
    const uint32_t a = sched_spawn("test-a", test_thread, (void *)&test_counts[0]);
    const uint32_t b = sched_spawn("test-b", test_thread, (void *)&test_counts[1]);
    if (a == 0 || b == 0) {
        panic("sched self-test: cannot start threads");
    }
    const uint64_t deadline = pit_ticks() + 100;
    while ((sched_alive(a) || sched_alive(b)) && pit_ticks() < deadline) {
        sched_sleep(1);
    }
    if (sched_alive(a) || sched_alive(b) || test_counts[0] != 4 || test_counts[1] != 4) {
        panic("sched self-test: threads did not run to the end");
    }
    kill_self_test();
    kill_frees_test();
    late_sleep_test();
    const bool enabled = spin_lock_irqsave(&sched_lock);
    reap();
    spin_unlock_irqrestore(&sched_lock, enabled);
    free_reaped();
    char number[FORMAT_DEC_U64_BUFFER_SIZE];
    format_dec_u64(number, sizeof number, switches - switches_before);
    console_write("[sched] self-test: 2 threads ran, slept, were preempted and exited; ");
    console_write(number);
    console_write(" switches; a thread killed holding a mutex ended when it let go; killed "
                  "threads freed their heap memory\n");
}

/* ---- The SMP self-test ------------------------------------------------- */

#define SMP_TEST_PINNED_MAX  4 /* one per CPU, on the first four */
#define SMP_TEST_FREE        3 /* may run anywhere */
#define SMP_TEST_ROUNDS      200
#define SMP_TEST_CHILD_EVERY 50 /* rounds between children */

struct smp_worker {
    int pinned;             /* its CPU, or -1 */
    volatile uint32_t cpus; /* bit n: it ran on CPU n */
    volatile uint32_t failures;
    volatile uint32_t children_ended;
};

static struct smp_worker smp_workers[SMP_TEST_PINNED_MAX + SMP_TEST_FREE];
static struct spinlock smp_test_lock = SPINLOCK_INIT("sched: SMP test lock taken twice");
static uint64_t smp_test_counter; /* plain: only smp_test_lock keeps it right */

static uint32_t cpu_bit(void)
{
    const bool enabled = cpu_interrupts_save();
    const uint32_t bit = 1u << smp_cpu_index();
    cpu_interrupts_restore(enabled);
    return bit;
}

static void smp_child(void *argument)
{
    struct smp_worker *w = argument;
    __atomic_fetch_or(&w->cpus, cpu_bit(), __ATOMIC_RELAXED);
    __atomic_fetch_add(&w->children_ended, 1, __ATOMIC_RELAXED);
}

static void smp_worker_run(void *argument)
{
    struct smp_worker *w = argument;
    uint32_t seed = (uint32_t)(uintptr_t)argument * 2654435761u + 7;
    for (unsigned int round = 0; round < SMP_TEST_ROUNDS; round++) {
        const uint32_t bit = cpu_bit();
        if (w->pinned >= 0 && bit != 1u << w->pinned) {
            w->failures++; /* a pinned thread ran elsewhere */
        }
        __atomic_fetch_or(&w->cpus, bit, __ATOMIC_RELAXED);
        seed = seed * 1103515245u + 12345u;
        const size_t size = 16 + (seed >> 8) % 2000;
        const uint8_t mark = (uint8_t)(seed >> 16);
        uint8_t *bytes = kmalloc(size);
        const uint64_t page = pmm_alloc_page();
        if (bytes == NULL || page == PMM_NO_PAGE) {
            w->failures++;
        } else {
            for (size_t i = 0; i < size; i++) {
                bytes[i] = mark;
            }
            uint8_t *in_page = pmm_physical_to_virtual(page);
            in_page[0] = mark;
            in_page[4095] = mark;
            if (sched_switch_count() % 2 == 0) {
                sched_yield(); /* let another thread touch the allocators meanwhile */
            }
            for (size_t i = 0; i < size; i++) {
                if (bytes[i] != mark) {
                    w->failures++;
                    break;
                }
            }
            if (in_page[0] != mark || in_page[4095] != mark) {
                w->failures++;
            }
        }
        kfree(bytes);
        if (page != PMM_NO_PAGE) {
            pmm_free_page(page);
        }
        const bool enabled = spin_lock_irqsave(&smp_test_lock);
        smp_test_counter++;
        spin_unlock_irqrestore(&smp_test_lock, enabled);
        if (round % SMP_TEST_CHILD_EVERY == 0) {
            /* A thread made and ended from whichever CPU this one is on. */
            const uint32_t child =
                w->pinned >= 0 ? sched_spawn_on((unsigned int)w->pinned, "smp-child", smp_child, w)
                               : sched_spawn("smp-child", smp_child, w);
            if (child == 0) {
                w->failures++;
            } else {
                sched_wait(child);
            }
        }
        if (round % 31 == 0) {
            sched_sleep(1);
        }
    }
}

static unsigned int bits_set(uint32_t value)
{
    unsigned int count = 0;
    for (; value != 0; value &= value - 1) {
        count++;
    }
    return count;
}

static void write_number(uint64_t value)
{
    char number[FORMAT_DEC_U64_BUFFER_SIZE];
    format_dec_u64(number, sizeof number, value);
    console_write(number);
}

/* ---- User-space TLB shootdown ------------------------------------------ */

#define UTLB_ADDRESS   0x400000ull /* a user-half page of the test's space */
#define UTLB_OLD_VALUE 0x4f4c442d55534552ull
#define UTLB_NEW_VALUE 0x4e45572d55534552ull

static volatile uint64_t utlb_seen[2];
static volatile uint32_t utlb_ready;
static volatile uint32_t utlb_go;

/* Runs on CPU 1 in the test's address space: reads the user page (its
 * translation is then in CPU 1's TLB), waits, and reads it again. */
static void utlb_reader(void *argument)
{
    (void)argument;
    volatile const uint64_t *page = (volatile const uint64_t *)UTLB_ADDRESS;
    cpu_stac(); /* SMAP: the kernel reads a user page on purpose */
    utlb_seen[0] = *page;
    cpu_clac();
    atomic_store_u32(&utlb_ready, 1);
    while (atomic_load_u32(&utlb_go) == 0) {
        cpu_pause();
    }
    cpu_stac();
    utlb_seen[1] = *page;
    cpu_clac();
}

/*
 * A user page of an address space loaded on CPU 1 is unmapped and freed
 * from CPU 0, and a new page mapped in its place: CPU 1 must read the new
 * one, which only a shootdown makes sure of (vmm_space_unmap_free()). The
 * space is then destroyed by reap() once its thread has ended there.
 */
static void user_tlb_test(void)
{
    const uint64_t free_before = pmm_free_page_count();
    const uint64_t space = vmm_space_create();
    volatile uint64_t *old_page =
        space != 0 ? (volatile uint64_t *)vmm_space_map_new(space, UTLB_ADDRESS, PTE_NO_EXECUTE)
                   : NULL;
    if (old_page == NULL) {
        panic("sched user TLB test: no memory");
    }
    *old_page = UTLB_OLD_VALUE;
    uint64_t old_frame = 0, flags = 0;
    vmm_space_translate(space, UTLB_ADDRESS, &old_frame, &flags);

    const bool enabled = spin_lock_irqsave(&sched_lock);
    const struct thread *t = spawn_locked(space, "utlb-reader", utlb_reader, NULL, 1);
    const uint32_t id = t != NULL ? t->id : 0;
    spin_unlock_irqrestore(&sched_lock, enabled);
    free_reaped();
    if (id == 0) {
        panic("sched user TLB test: cannot start the reader");
    }
    const uint64_t deadline = pit_ticks() + 10 * 100;
    while (atomic_load_u32(&utlb_ready) == 0 && pit_ticks() < deadline) {
        sched_sleep(1);
    }
    if (atomic_load_u32(&utlb_ready) == 0) {
        panic("sched user TLB test: the reader did not run on CPU 1");
    }

    const uint64_t shootdowns_before = smp_shootdown_count();
    if (!vmm_space_unmap_free(space, UTLB_ADDRESS)) {
        panic("sched user TLB test: the page was not mapped");
    }
    /* Hold the freed frame, so the new page is another one: a stale
     * translation then reads the held frame, not the new value. */
    const uint64_t held = pmm_alloc_page();
    volatile uint64_t *new_page =
        (volatile uint64_t *)vmm_space_map_new(space, UTLB_ADDRESS, PTE_NO_EXECUTE);
    uint64_t new_frame = 0;
    if (held == 0 || new_page == NULL ||
        !vmm_space_translate(space, UTLB_ADDRESS, &new_frame, &flags) || new_frame == old_frame) {
        panic("sched user TLB test: could not map a different page");
    }
    *new_page = UTLB_NEW_VALUE;
    const uint64_t shootdowns = smp_shootdown_count() - shootdowns_before;
    atomic_store_u32(&utlb_go, 1);
    if (!wait_ended(id, 10 * 100)) {
        panic("sched user TLB test: the reader did not end");
    }
    pmm_free_page(held);
    const bool again = spin_lock_irqsave(&sched_lock);
    reap(); /* destroys the space: its thread ended on CPU 1 */
    spin_unlock_irqrestore(&sched_lock, again);
    free_reaped();
    if (utlb_seen[0] != UTLB_OLD_VALUE || utlb_seen[1] != UTLB_NEW_VALUE) {
        panic("sched user TLB test: CPU 1 kept a stale user translation");
    }
    if (pmm_free_page_count() != free_before) {
        panic("sched user TLB test: the address space's pages were not all freed");
    }
    console_write("[sched] user TLB shootdown: CPU 1 read the remapped user page (");
    write_number(shootdowns);
    console_write(" shootdown); the space was freed after its thread ended there\n");
}

/* ---- Randomized SMP stress, with a seed -------------------------------- */

#define STRESS_WORKERS  5
#define STRESS_SLEEPERS 3

struct stress_child {
    uint64_t address; /* a user page of its space */
    uint64_t expect;  /* what the page holds */
    int pinned;       /* the CPU it must run on, or ANY_CPU */
    volatile bool ok;
};

struct stress_worker {
    uint64_t random; /* xorshift64 state, from the seed */
    unsigned int rounds;
    unsigned int mappings, spaces, pinned_children, wakes, increments, failures;
};

static struct stress_worker stress_workers[STRESS_WORKERS];
static uint32_t stress_sleepers[STRESS_SLEEPERS];
static volatile uint32_t stress_progress; /* rounds done, all workers */
static struct spinlock stress_lock = SPINLOCK_INIT("sched: stress lock taken twice");
static uint64_t stress_counter; /* plain: only stress_lock keeps it right */

static uint64_t stress_next(struct stress_worker *w)
{
    w->random ^= w->random << 13;
    w->random ^= w->random >> 7;
    w->random ^= w->random << 17;
    return w->random;
}

static void stress_child_run(void *argument)
{
    struct stress_child *c = argument;
    const unsigned int first = smp_cpu_index();
    cpu_stac(); /* SMAP: its own user page, on purpose */
    const bool seen = *(volatile const uint64_t *)c->address == c->expect;
    cpu_clac();
    const unsigned int last = smp_cpu_index();
    c->ok = seen && (c->pinned == ANY_CPU ||
                     (first == (unsigned int)c->pinned && last == (unsigned int)c->pinned));
}

static void stress_sleeper(void *argument)
{
    (void)argument;
    while (!sched_exit_requested()) {
        sched_sleep(1000); /* woken early by the workers' sched_wake() */
    }
}

/* A user address space with one page, run by a child thread (pinned to a
 * random CPU half the time); its space is destroyed by reap() after it
 * ends, while the other workers switch address spaces on every CPU. */
static void stress_space(struct stress_worker *w)
{
    const uint64_t space = vmm_space_create();
    const uint64_t address = UTLB_ADDRESS + (stress_next(w) % 16) * PAGING_PAGE_SIZE;
    volatile uint64_t *page =
        space != 0 ? (volatile uint64_t *)vmm_space_map_new(space, address, PTE_NO_EXECUTE) : NULL;
    if (page == NULL) {
        if (space != 0) {
            vmm_space_destroy(space);
        }
        w->failures++;
        return;
    }
    struct stress_child child = {address, stress_next(w), ANY_CPU, false};
    *page = child.expect;
    if (stress_next(w) % 2 == 0) {
        child.pinned = (int)(stress_next(w) % sched_active_cpus());
    }
    const bool enabled = spin_lock_irqsave(&sched_lock);
    const struct thread *t =
        spawn_locked(space, "stress-child", stress_child_run, &child, child.pinned);
    const uint32_t id = t != NULL ? t->id : 0;
    spin_unlock_irqrestore(&sched_lock, enabled);
    free_reaped();
    if (id == 0) {
        vmm_space_destroy(space); /* no free slot: never loaded anywhere */
        return;
    }
    if (!wait_ended(id, 30 * 100)) {
        panic("sched SMP stress: a child thread did not end within 30 s");
    }
    w->failures += child.ok ? 0 : 1;
    w->spaces++;
    w->pinned_children += child.pinned != ANY_CPU ? 1 : 0;
}

static void stress_worker_run(void *argument)
{
    struct stress_worker *w = argument;
    for (unsigned int round = 0; round < w->rounds; round++) {
        switch (stress_next(w) % 6) {
        case 0: { /* kernel pages mapped and unmapped: shootdowns from every CPU */
            const unsigned int pages = 1 + (unsigned int)(stress_next(w) % 4);
            const uint64_t address = vmm_alloc_pages(pages);
            if (address == 0) {
                w->failures++;
                break;
            }
            for (unsigned int i = 0; i < pages; i++) {
                *(volatile uint64_t *)(address + i * PAGING_PAGE_SIZE) = address + i;
            }
            for (unsigned int i = 0; i < pages; i++) {
                w->failures +=
                    *(volatile uint64_t *)(address + i * PAGING_PAGE_SIZE) != address + i;
            }
            vmm_free_pages(address, pages);
            w->mappings++;
            break;
        }
        case 1: { /* heap blocks of random sizes */
            const size_t size = 16 + (size_t)(stress_next(w) % 4000);
            volatile uint8_t *block = kmalloc(size);
            if (block == NULL) {
                w->failures++;
                break;
            }
            const uint8_t mark = (uint8_t)round;
            for (size_t i = 0; i < size; i++) {
                block[i] = mark;
            }
            for (size_t i = 0; i < size; i++) {
                w->failures += block[i] != mark;
            }
            kfree((void *)block);
            break;
        }
        case 2:
            stress_space(w);
            break;
        case 3: /* wake a sleeper, perhaps one that is ending or has ended */
            sched_wake(stress_sleepers[stress_next(w) % STRESS_SLEEPERS]);
            w->wakes++;
            break;
        case 4: { /* one lock, contended from every CPU */
            const bool enabled = spin_lock_irqsave(&stress_lock);
            stress_counter++;
            spin_unlock_irqrestore(&stress_lock, enabled);
            w->increments++;
            break;
        }
        default:
            if (stress_next(w) % 2 == 0) {
                sched_yield();
            } else {
                sched_sleep(1);
            }
            break;
        }
        atomic_fetch_add_u32(&stress_progress, 1);
    }
}

void sched_smp_stress(uint64_t seed, unsigned int rounds)
{
    const unsigned int cpu_count = sched_active_cpus();
    if (cpu_count <= 1 || rounds == 0) {
        return;
    }
    const struct kheap_stats heap_before = kheap_stats();
    const uint64_t free_before = pmm_free_page_count();
    const uint64_t shootdowns_before = smp_shootdown_count();
    uint64_t steals = 0;
    for (unsigned int i = 0; i < SMP_CPU_MAX; i++) {
        steals -= cpus[i].steals;
    }
    for (unsigned int i = 0; i < STRESS_SLEEPERS; i++) {
        stress_sleepers[i] = sched_spawn("stress-sleeper", stress_sleeper, NULL);
        if (stress_sleepers[i] == 0) {
            panic("sched SMP stress: cannot start a sleeper");
        }
    }
    uint32_t ids[STRESS_WORKERS];
    for (unsigned int i = 0; i < STRESS_WORKERS; i++) {
        struct stress_worker *w = &stress_workers[i];
        *w = (struct stress_worker){0};
        w->random = (seed + 1) * 0x9e3779b97f4a7c15ull + i; /* never 0 */
        w->random = w->random != 0 ? w->random : 1;
        w->rounds = rounds;
        ids[i] = sched_spawn("stress-worker", stress_worker_run, w);
        if (ids[i] == 0) {
            panic("sched SMP stress: cannot start a worker");
        }
    }
    /* Halfway, the sleepers are asked to end while the wake-ups go on. */
    const uint64_t limit = (uint64_t)(rounds / 5 + 60) * 100;
    const uint64_t deadline = pit_ticks() + limit;
    while (atomic_load_u32(&stress_progress) < STRESS_WORKERS * rounds / 2 &&
           pit_ticks() < deadline) {
        sched_sleep(1);
    }
    for (unsigned int i = 0; i < STRESS_SLEEPERS; i++) {
        sched_request_exit(stress_sleepers[i]);
    }
    unsigned int increments = 0, mappings = 0, spaces = 0, pinned = 0, wakes = 0;
    for (unsigned int i = 0; i < STRESS_WORKERS; i++) {
        if (!wait_ended(ids[i], limit)) {
            panic("sched SMP stress: a worker did not end in time");
        }
        const struct stress_worker *w = &stress_workers[i];
        if (w->failures != 0) {
            panic("sched SMP stress: a check failed (memory, user page or affinity)");
        }
        increments += w->increments;
        mappings += w->mappings;
        spaces += w->spaces;
        pinned += w->pinned_children;
        wakes += w->wakes;
    }
    for (unsigned int i = 0; i < STRESS_SLEEPERS; i++) {
        if (!wait_ended(stress_sleepers[i], 10 * 100)) {
            panic("sched SMP stress: a sleeper asked to end did not");
        }
    }
    const bool enabled = spin_lock_irqsave(&sched_lock);
    reap();
    spin_unlock_irqrestore(&sched_lock, enabled);
    free_reaped();
    if (stress_counter != increments) {
        panic("sched SMP stress: a locked increment was lost");
    }
    const struct kheap_stats heap_after = kheap_stats();
    const uint64_t heap_growth =
        (heap_after.chunk_bytes - heap_before.chunk_bytes) / PAGING_PAGE_SIZE;
    if (heap_after.allocation_count != heap_before.allocation_count ||
        free_before - pmm_free_page_count() > heap_growth) {
        panic("sched SMP stress: memory was not given back");
    }
    for (unsigned int i = 0; i < SMP_CPU_MAX; i++) {
        steals += cpus[i].steals;
    }
    console_write("[sched] SMP stress (seed ");
    write_number(seed);
    console_write(", ");
    write_number(rounds);
    console_write(" rounds): ");
    write_number(STRESS_WORKERS);
    console_write(" threads on ");
    write_number(cpu_count);
    console_write(" CPUs; ");
    write_number(mappings);
    console_write(" kernel mappings, ");
    write_number(spaces);
    console_write(" user spaces made and destroyed (");
    write_number(pinned);
    console_write(" pinned, all ran where pinned), ");
    write_number(wakes);
    console_write(" wake-ups while ");
    write_number(STRESS_SLEEPERS);
    console_write(" sleepers ended, ");
    write_number(smp_shootdown_count() - shootdowns_before);
    console_write(" shootdowns, ");
    write_number(steals);
    console_write(" steals; nothing lost\n");
}

void sched_smp_self_test(void)
{
    const unsigned int cpu_count = sched_active_cpus();
    if (cpu_count <= 1) {
        return;
    }
    const unsigned int pinned = cpu_count < SMP_TEST_PINNED_MAX ? cpu_count : SMP_TEST_PINNED_MAX;
    const unsigned int workers = pinned + SMP_TEST_FREE;
    const size_t heap_before = kheap_stats().allocation_count;
    uint64_t steals = 0;
    for (unsigned int i = 0; i < SMP_CPU_MAX; i++) {
        steals -= cpus[i].steals;
    }
    uint32_t ids[SMP_TEST_PINNED_MAX + SMP_TEST_FREE];
    for (unsigned int i = 0; i < workers; i++) {
        struct smp_worker *w = &smp_workers[i];
        w->pinned = i < pinned ? (int)i : -1;
        ids[i] = w->pinned >= 0 ? sched_spawn_on(i, "smp-pinned", smp_worker_run, w)
                                : sched_spawn("smp-free", smp_worker_run, w);
        if (ids[i] == 0) {
            panic("sched SMP self-test: cannot start a thread");
        }
    }
    for (unsigned int i = 0; i < workers; i++) {
        if (!wait_ended(ids[i], 30 * 100)) {
            panic("sched SMP self-test: a thread did not end within 30 s");
        }
    }
    /* The children: every worker waited for each of its own. */
    const bool enabled = spin_lock_irqsave(&sched_lock);
    reap();
    spin_unlock_irqrestore(&sched_lock, enabled);
    free_reaped();

    const unsigned int children_each =
        (SMP_TEST_ROUNDS + SMP_TEST_CHILD_EVERY - 1) / SMP_TEST_CHILD_EVERY;
    uint32_t ran_on = 0;
    unsigned int migrated = 0;
    for (unsigned int i = 0; i < workers; i++) {
        const struct smp_worker *w = &smp_workers[i];
        if (w->failures != 0) {
            panic("sched SMP self-test: a thread saw an allocation or placement failure");
        }
        if (w->children_ended != children_each) {
            panic("sched SMP self-test: a child thread did not run to its end");
        }
        if (w->pinned >= 0 && w->cpus != 1u << w->pinned) {
            panic("sched SMP self-test: a pinned thread ran on another CPU");
        }
        if (w->pinned < 0 && bits_set(w->cpus) > 1) {
            migrated++;
        }
        ran_on |= w->cpus;
    }
    if (bits_set(ran_on) < pinned) {
        panic("sched SMP self-test: a CPU ran none of the threads");
    }
    if (smp_test_counter != (uint64_t)workers * SMP_TEST_ROUNDS) {
        panic("sched SMP self-test: a locked increment was lost");
    }
    if (kheap_stats().allocation_count != heap_before) {
        panic("sched SMP self-test: heap memory was not given back");
    }
    console_write("[sched] SMP self-test: ");
    write_number(workers);
    console_write(" threads (");
    write_number(pinned);
    console_write(" pinned, one per CPU) x ");
    write_number(SMP_TEST_ROUNDS);
    console_write(" rounds of kmalloc, kfree and pages on ");
    write_number(bits_set(ran_on));
    console_write(" CPUs; ");
    write_number(workers * children_each);
    console_write(" child threads started and ended; ");
    write_number(smp_test_counter);
    console_write(" locked increments, none lost; ");
    write_number(migrated);
    console_write(" of ");
    write_number(SMP_TEST_FREE);
    console_write(" free threads moved between CPUs; ");
    for (unsigned int i = 0; i < SMP_CPU_MAX; i++) {
        steals += cpus[i].steals;
    }
    write_number(steals);
    console_write(" stolen from other run queues\n");
    user_tlb_test();
}
