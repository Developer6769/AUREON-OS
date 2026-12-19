/*
 * kernel/sched.c - Kernel threads and a round-robin scheduler. See sched.h.
 */
#include "kernel/sched.h"

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/smp.h"
#include "arch/x86_64/spinlock.h"
#include "arch/x86_64/tss.h"
#include "drivers/timer/pit.h"
#include "kernel/console.h"
#include "kernel/panic.h"
#include "lib/format.h"
#include "mm/kheap.h"
#include "mm/vmm.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define STACK_PAGES 4 /* 16 KiB */

struct thread {
    enum sched_state state;
    uint32_t id;
    char name[SCHED_NAME_MAX + 1];
    uint64_t rsp;       /* saved while not running */
    uint64_t stack;     /* bottom, from vmm_alloc_pages(); 0 for thread 0 */
    uint64_t wake_tick; /* while sleeping */
    uint64_t space;     /* user address space (PML4), or 0: the kernel's */
    uint64_t ticks;
    bool exit_requested;             /* end at the next return to user mode */
    unsigned int locks_held;         /* mutexes it holds */
    const struct mutex *waiting_for; /* while blocked */
    bool killed;                     /* the exit was asked by sched_kill() */
    uint64_t kill_deadline;          /* killed kernel thread: forced to end after this tick */
    void (*release)(void *);         /* frees what it owns if forced to end, or NULL */
    void *release_argument;
};

void context_switch(uint64_t *save_rsp, uint64_t new_rsp);
void context_switch_start(void);
__attribute__((noreturn)) void sched_thread_start(void (*entry)(void *), void *argument);

static struct thread threads[SCHED_MAX_THREADS];
static struct thread *current;
static uint32_t next_id;
static unsigned int quantum_left;
static volatile bool need_switch;
static uint64_t switches;
static bool initialized;
static bool in_schedule; /* an interrupt while it waits must not re-enter it */

/*
 * Guards everything above. Held across context_switch(): the thread that
 * takes it to switch away is not the one that lets go of it, which is the
 * thread switched to (when it returns from its own schedule(), or in
 * sched_thread_start() the first time). Order: before the process table's
 * lock is never taken inside it; inside it, the heap, vmm and pmm locks.
 */
static struct spinlock sched_lock = SPINLOCK_INIT("sched: lock taken twice on one CPU");

static void schedule(void);

__attribute__((noreturn)) static void panic_mutex(const char *what, const struct mutex *m)
{
    console_write("[sched] mutex ");
    console_write(m->name != NULL ? m->name : "(unnamed)");
    console_write(" in thread ");
    console_write(current->name);
    console_write("\n");
    panic(what);
}

void sched_init(const char *name)
{
    struct thread *t = &threads[0];
    t->state = SCHED_READY;
    t->id = next_id++;
    size_t i = 0;
    for (; name[i] != '\0' && i < SCHED_NAME_MAX; i++) {
        t->name[i] = name[i];
    }
    t->name[i] = '\0';
    current = t;
    quantum_left = SCHED_QUANTUM_TICKS;
    initialized = true;
}

/* End a killed kernel thread that did not end itself within the grace
 * period: it holds no mutex, and its release hook frees what it owns. */
static void force_end(struct thread *t)
{
    void (*release)(void *) = t->release;
    t->release = NULL;
    t->state = SCHED_DEAD;
    if (release != NULL) {
        release(t->release_argument);
    }
}

/* Free the stacks of threads that exited (never the running one's), first
 * forcing out killed kernel threads whose grace period is over. */
static void reap(void)
{
    const uint64_t now = pit_ticks();
    for (size_t i = 1; i < SCHED_MAX_THREADS; i++) {
        struct thread *t = &threads[i];
        if (t->killed && t->space == 0 && t->locks_held == 0 && t != current &&
            (t->state == SCHED_READY || t->state == SCHED_SLEEPING) && now >= t->kill_deadline) {
            force_end(t);
        }
        if (t->state == SCHED_DEAD && t != current) {
            vmm_space_destroy(t->space);
            t->space = 0;
            vmm_free_pages(t->stack, STACK_PAGES);
            t->stack = 0;
            t->state = SCHED_UNUSED;
        }
    }
}

/* Wake sleepers whose time has come. */
static void wake_sleepers(void)
{
    const uint64_t now = pit_ticks();
    for (size_t i = 0; i < SCHED_MAX_THREADS; i++) {
        if (threads[i].state == SCHED_SLEEPING && now >= threads[i].wake_tick) {
            threads[i].state = SCHED_READY;
        }
    }
}

/* The next ready thread after the current one, or NULL. */
static struct thread *pick_next(void)
{
    wake_sleepers();
    const size_t at = (size_t)(current - threads);
    for (size_t step = 1; step <= SCHED_MAX_THREADS; step++) {
        struct thread *t = &threads[(at + step) % SCHED_MAX_THREADS];
        if (t->state == SCHED_READY) {
            return t;
        }
    }
    return NULL;
}

/*
 * Switch to the next ready thread; with sched_lock held (so interrupts
 * off). If none is ready (the current one sleeps), let go of the lock,
 * wait for an interrupt and look again: a sleeper's tick, or a key that
 * makes something runnable. Thread 0 never exits, so this is only reached
 * while it lives.
 */
static void schedule(void)
{
    in_schedule = true;
    struct thread *next = pick_next();
    while (next == NULL) {
        spin_unlock_irqs_off(&sched_lock); /* the interrupt's handler may need it */
        cpu_enable_interrupts_and_wait();
        cpu_disable_interrupts();
        spin_lock_irqs_off(&sched_lock);
        next = pick_next();
    }
    in_schedule = false;
    quantum_left = SCHED_QUANTUM_TICKS;
    need_switch = false;
    if (next == current) {
        return;
    }
    struct thread *previous = current;
    current = next;
    switches++;
    /* A user thread enters the kernel on its own kernel stack, and runs
     * in its own address space. */
    if (next->stack != 0) {
        tss_set_kernel_stack(next->stack + STACK_PAGES * 0x1000ull);
    }
    vmm_space_switch(next->space);
    context_switch(&previous->rsp, next->rsp);
    /* Back in `previous`, some time later. */
}

__attribute__((noreturn)) void sched_thread_start(void (*entry)(void *), void *argument)
{
    spin_unlock_irqs_off(&sched_lock); /* taken by the thread that switched here */
    cpu_enable_interrupts();
    entry(argument);
    sched_exit();
}

uint32_t sched_spawn(const char *name, void (*entry)(void *argument), void *argument)
{
    return sched_spawn_in(0, name, entry, argument);
}

static struct thread *spawn_locked(uint64_t space, const char *name, void (*entry)(void *argument),
                                   void *argument);

uint32_t sched_spawn_owned(const char *name, void (*entry)(void *argument), void *argument,
                           void (*release)(void *argument))
{
    const bool enabled = spin_lock_irqsave(&sched_lock);
    struct thread *t = spawn_locked(0, name, entry, argument);
    if (t != NULL) {
        t->release = release;
        t->release_argument = argument;
    }
    const uint32_t id = t != NULL ? t->id : 0;
    spin_unlock_irqrestore(&sched_lock, enabled);
    return id;
}

uint32_t sched_spawn_in(uint64_t space, const char *name, void (*entry)(void *argument),
                        void *argument)
{
    const bool enabled = spin_lock_irqsave(&sched_lock);
    const struct thread *t = spawn_locked(space, name, entry, argument);
    const uint32_t id = t != NULL ? t->id : 0;
    spin_unlock_irqrestore(&sched_lock, enabled);
    return id;
}

/* A new ready thread, or NULL (no free slot, or no memory for a stack). */
static struct thread *spawn_locked(uint64_t space, const char *name, void (*entry)(void *argument),
                                   void *argument)
{
    reap();
    struct thread *t = NULL;
    for (size_t i = 1; i < SCHED_MAX_THREADS && t == NULL; i++) {
        if (threads[i].state == SCHED_UNUSED) {
            t = &threads[i];
        }
    }
    const uint64_t stack = t == NULL ? 0 : vmm_alloc_pages(STACK_PAGES);
    if (stack == 0) {
        return NULL;
    }
    /* The first context_switch() into it pops six registers and returns to
     * context_switch_start, leaving RSP 16-byte aligned. */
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
    t->space = space;
    t->id = next_id++;
    t->ticks = 0;
    t->exit_requested = false; /* the slot may be a stopped thread's */
    t->locks_held = 0;
    t->waiting_for = NULL;
    t->killed = false;
    t->kill_deadline = 0;
    t->release = NULL;
    t->release_argument = NULL;
    size_t i = 0;
    for (; name[i] != '\0' && i < SCHED_NAME_MAX; i++) {
        t->name[i] = name[i];
    }
    t->name[i] = '\0';
    t->state = SCHED_READY;
    return t;
}

void sched_yield(void)
{
    const bool enabled = spin_lock_irqsave(&sched_lock);
    schedule();
    spin_unlock_irqrestore(&sched_lock, enabled);
}

void sched_sleep(uint64_t ticks)
{
    const bool enabled = spin_lock_irqsave(&sched_lock);
    reap(); /* free ended threads soon, not only at the next spawn */
    current->wake_tick = pit_ticks() + ticks;
    current->state = SCHED_SLEEPING;
    schedule();
    spin_unlock_irqrestore(&sched_lock, enabled);
}

__attribute__((noreturn)) void sched_exit(void)
{
    cpu_disable_interrupts();
    spin_lock_irqs_off(&sched_lock); /* never let go: the next thread does */
    if (current == &threads[0]) {
        panic("sched_exit: thread 0 cannot exit");
    }
    if (current->locks_held != 0) {
        panic("sched_exit: the thread holds a mutex");
    }
    current->release = NULL; /* ended by itself: it freed what it owns */
    current->state = SCHED_DEAD;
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
    if (t->state == SCHED_SLEEPING && t->locks_held == 0) {
        t->wake_tick = 0;
    }
}

void sched_wake(uint32_t id)
{
    const bool enabled = spin_lock_irqsave(&sched_lock);
    struct thread *t = find(id);
    if (t != NULL && t->state == SCHED_SLEEPING) {
        t->wake_tick = 0;
        need_switch = true; /* let it run at the end of this interrupt */
    }
    spin_unlock_irqrestore(&sched_lock, enabled);
}

bool sched_kill(uint32_t id)
{
    const bool enabled = spin_lock_irqsave(&sched_lock);
    struct thread *t = find(id);
    const bool found = t != NULL && t != &threads[0] && t != current;
    if (found) {
        if (!t->killed) { /* a second kill does not extend the grace period */
            t->kill_deadline = pit_ticks() + SCHED_KILL_GRACE_TICKS;
        }
        t->killed = true;
        /* A user program ends at its next return to user mode (see
         * syscall_dispatch() and irq_dispatch()). A kernel thread ends when
         * it lets go of its last mutex (mutex_unlock()), or by itself once
         * it sees sched_exit_requested(), freeing what it holds; one that
         * does neither within the grace period is ended by reap(), and its
         * release hook frees what it owns. */
        ask_to_end(t);
    }
    spin_unlock_irqrestore(&sched_lock, enabled);
    return found;
}

/* ---- Mutexes ------------------------------------------------------------ */

void mutex_lock(struct mutex *m)
{
    const bool enabled = spin_lock_irqsave(&sched_lock);
    if (current == NULL) {
        m->locked = true; /* before sched_init(): nothing else runs */
        spin_unlock_irqrestore(&sched_lock, enabled);
        return;
    }
    if (m->locked && m->owner == current->id) {
        panic_mutex("mutex_lock: already held by this thread", m);
    }
    while (m->locked) {
        current->state = SCHED_BLOCKED;
        current->waiting_for = m;
        schedule();
    }
    m->locked = true;
    m->owner = current->id;
    current->locks_held++;
    spin_unlock_irqrestore(&sched_lock, enabled);
}

void mutex_unlock(struct mutex *m)
{
    const bool enabled = spin_lock_irqsave(&sched_lock);
    if (current == NULL) {
        m->locked = false;
        spin_unlock_irqrestore(&sched_lock, enabled);
        return;
    }
    if (!m->locked || m->owner != current->id) {
        panic_mutex("mutex_unlock: not held by this thread", m);
    }
    m->locked = false;
    m->owner = 0;
    current->locks_held--;
    /* Wake every waiter: each looks again, and one takes it. */
    for (size_t i = 0; i < SCHED_MAX_THREADS; i++) {
        if (threads[i].state == SCHED_BLOCKED && threads[i].waiting_for == m) {
            threads[i].state = SCHED_READY;
            threads[i].waiting_for = NULL;
        }
    }
    /* A kernel thread asked to end goes once it holds nothing. */
    const bool end = current->locks_held == 0 && current->exit_requested && current->space == 0 &&
                     current != &threads[0];
    spin_unlock_irqrestore(&sched_lock, enabled);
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
    return current->id;
}

uint64_t sched_current_space(void)
{
    return current->space;
}

const char *sched_current_name(void)
{
    return current->name;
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
    return current != NULL && current->exit_requested;
}

bool sched_current_killed(void)
{
    return current != NULL && current->killed;
}

void sched_wait(uint32_t id)
{
    while (sched_alive(id)) {
        sched_sleep(1);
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
        info->current = t == current;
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

void sched_tick(void)
{
    if (!initialized) {
        return;
    }
    spin_lock_irqs_off(&sched_lock); /* from the timer's interrupt */
    current->ticks++;
    if (quantum_left > 0) {
        quantum_left--;
    }
    if (quantum_left == 0) {
        need_switch = true;
    }
    spin_unlock_irqs_off(&sched_lock);
}

void sched_irq_exit(void)
{
    /* Threads run on the boot CPU only: an AP's interrupt switches nothing. */
    if (!initialized || smp_cpu_index() != 0) {
        return;
    }
    spin_lock_irqs_off(&sched_lock); /* interrupts are off: an interrupt's end */
    if (need_switch && !in_schedule) {
        schedule();
    }
    spin_unlock_irqs_off(&sched_lock);
}

bool sched_others_ready(void)
{
    const bool enabled = spin_lock_irqsave(&sched_lock);
    const struct thread *next = pick_next();
    spin_unlock_irqrestore(&sched_lock, enabled);
    return next != NULL && next != current;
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
    const bool enabled = spin_lock_irqsave(&sched_lock);
    reap();
    spin_unlock_irqrestore(&sched_lock, enabled);
    char number[FORMAT_DEC_U64_BUFFER_SIZE];
    format_dec_u64(number, sizeof number, switches - switches_before);
    console_write("[sched] self-test: 2 threads ran, slept, were preempted and exited; ");
    console_write(number);
    console_write(" switches; a thread killed holding a mutex ended when it let go; killed "
                  "threads freed their heap memory\n");
}
