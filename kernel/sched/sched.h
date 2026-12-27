/*
 * kernel/sched/sched.h - Kernel threads and a preemptive round-robin scheduler.
 *
 * Every thread runs in ring 0 on its own 16 KiB stack (with an unmapped
 * guard page below it). The code that calls sched_init() becomes thread 0,
 * the shell. The timer interrupt counts each thread's ticks; after
 * SCHED_QUANTUM_TICKS of them, the next ready thread takes over when the
 * interrupt returns. Threads can also give up the CPU (sched_yield()),
 * sleep for a number of ticks, and exit.
 *
 * Threads run on every CPU that sched_run_this_cpu() was called on (the
 * boot CPU from sched_init()); a thread runs on one CPU at a time, and may
 * move between CPUs unless it was pinned (sched_spawn_on(); thread 0 is
 * pinned to the boot CPU). Data shared between threads needs a lock:
 * turning interrupts off keeps other threads off this CPU only. See
 * docs/smp/SMP_DESIGN.md.
 */
#ifndef AUREON_KERNEL_SCHED_H
#define AUREON_KERNEL_SCHED_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SCHED_MAX_THREADS   64
#define SCHED_USER_THREADS  16 /* of one user, root excepted: programs and jobs */
#define SCHED_NAME_MAX      15
#define SCHED_QUANTUM_TICKS 5 /* 50 ms at 100 Hz */
/* A killed kernel thread that has not ended by itself after this long is
 * ended by force. */
#define SCHED_KILL_GRACE_TICKS 100 /* 1 s at 100 Hz */

enum sched_state {
    SCHED_UNUSED,
    SCHED_READY,    /* running, or waiting for its turn */
    SCHED_SLEEPING, /* until its wake tick */
    SCHED_BLOCKED,  /* waiting for a mutex */
    SCHED_DEAD,     /* exited; its stack is freed soon */
};

struct sched_info {
    uint32_t id;
    char name[SCHED_NAME_MAX + 1];
    enum sched_state state;
    bool current;
    uint64_t ticks; /* timer ticks it was running for */
};

/* Make the running code thread 0, named `name`. */
void sched_init(const char *name);

/*
 * Start a thread that runs entry(argument); returning from entry() ends it.
 * Returns its id, or 0 if there is no free slot or no memory.
 */
uint32_t sched_spawn(const char *name, void (*entry)(void *argument), void *argument);

/*
 * Like sched_spawn(), for a thread that owns `argument` and frees it (and
 * what hangs off it) before entry() returns. If the thread is killed and
 * does not end by itself within SCHED_KILL_GRACE_TICKS, it is ended by force
 * and release(argument) is called in its place, with interrupts disabled
 * (kfree() may be used). Not called when the thread ends by itself.
 */
uint32_t sched_spawn_owned(const char *name, void (*entry)(void *argument), void *argument,
                           void (*release)(void *argument));

/*
 * Like sched_spawn(), for a thread that runs in user address space `space`
 * (see vmm_space_create()), which it then owns: the space is destroyed
 * when the thread ends. If the thread cannot start, the caller keeps it.
 */
uint32_t sched_spawn_in(uint64_t space, const char *name, void (*entry)(void *argument),
                        void *argument);

/* Let the next ready thread run, if there is one. */
void sched_yield(void);

/* Like sched_spawn(), but the thread only ever runs on CPU `cpu`. */
uint32_t sched_spawn_on(unsigned int cpu, const char *name, void (*entry)(void *argument),
                        void *argument);

/* On an AP, with its timer ticking: from now on this CPU runs threads.
 * The code calling it becomes the CPU's idle thread; never returns. */
__attribute__((noreturn)) void sched_run_this_cpu(void);

/* CPUs that run threads. */
unsigned int sched_active_cpus(void);

struct sched_cpu_stats {
    uint64_t switches_in; /* threads (not idle) switched to */
    uint64_t busy_ticks;  /* timer ticks with a thread running */
    uint64_t idle_ticks;  /* timer ticks idle */
    uint64_t steals;      /* ready threads it took from other CPUs' queues */
    uint64_t lock_taken;  /* its run queue lock: times taken */
    uint64_t lock_waited; /* ... and times the taker had to wait */
    unsigned int queued;  /* threads ready on its queue, not running */
    /* Scheduling latency: from becoming ready (spawned, woken, preempted)
     * to running here, over latency_count switches. */
    uint64_t latency_count, latency_total_us, latency_max_us;
    uint64_t timed_wakeups; /* sleeps ended by their time running out */
};

/* TSC cycles in microseconds, at the rate measured since sched_init(). */
uint64_t sched_cycles_to_us(uint64_t cycles);

/* CPU `cpu`'s counts; false if that CPU runs no threads. */
bool sched_cpu_stats(unsigned int cpu, struct sched_cpu_stats *out);

/* The thread table's lock: times taken, and times the taker had to wait. */
void sched_lock_stats(uint64_t *acquired, uint64_t *contended);

/* With more than one CPU running threads: threads pinned to each CPU and
 * free ones allocate, yield, sleep and start children at once; logged.
 * Panics on a failure. Before other threads use the heap: it counts it. */
/* Randomized stress on every CPU, `rounds` per worker, from `seed` (the
 * same seed gives each worker the same actions; their interleaving still
 * varies): kernel mappings (shootdowns), heap blocks, user address spaces
 * made, run by a child (pinned to a random CPU half the time) and
 * destroyed, wake-ups of sleepers asked to end meanwhile, a contended lock.
 * Panics if anything is lost or ran where it should not. */
void sched_smp_stress(uint64_t seed, unsigned int rounds);

void sched_smp_self_test(void);

/* Sleep for at least `ticks` timer ticks; not at all if the thread was
 * asked to end since it last slept or waited. */
void sched_sleep(uint64_t ticks);

/* End the running thread. Thread 0 cannot exit. */
__attribute__((noreturn)) void sched_exit(void);

/*
 * End thread `id`: false if there is none, or it is thread 0 or the caller.
 * The thread is asked to end, never stopped while it holds a lock: a user
 * program ends at its next return to user mode; a kernel thread when it
 * lets go of its last lock, or when it sees sched_exit_requested() and
 * returns, freeing what it holds. A kernel thread that holds no lock and has
 * not ended after SCHED_KILL_GRACE_TICKS is ended by force, and the release
 * hook of sched_spawn_owned() frees what it owns (memory it allocated and
 * did not hang off that argument is lost). sched_alive() tells when it has
 * ended.
 */
bool sched_kill(uint32_t id);

/*
 * The user a thread runs as (0: root), which its children inherit; the
 * boot thread starts as root. A thread that is not root's cannot
 * sched_kill() another user's: false, as if there were none.
 */
uint32_t sched_current_uid(void);
void sched_set_current_uid(uint32_t uid);

/* End every thread of user `uid` but the caller, and wait until they have
 * ended; meanwhile none can start another. */
void sched_end_user(uint32_t uid);

/*
 * A mutex: one thread at a time holds it. A thread that finds it held
 * blocks, using no CPU, until its holder lets go. Only the holder may
 * unlock it, a thread may not lock one it already holds, and no thread
 * may exit holding one: each of these panics. sched_kill() never ends a
 * thread holding a mutex (see above). Not for interrupt handlers.
 * Initialize with MUTEX_INIT; it needs no other setup.
 */
struct mutex {
    bool locked;
    uint32_t owner;   /* the holder's thread id, while locked */
    const char *name; /* for panic messages */
};
#define MUTEX_INIT(text)                                                                           \
    {                                                                                              \
        false, 0, (text)                                                                           \
    }

void mutex_lock(struct mutex *m);
void mutex_unlock(struct mutex *m);

/* Whether the running thread was asked to end by sched_kill() (rather
 * than by sched_request_exit()). */
bool sched_current_killed(void);

/* Whether thread `id` exists and has not exited. */
bool sched_alive(uint32_t id);

/* The running thread's id, name, and user address space (0 if none). */
uint32_t sched_current_id(void);
const char *sched_current_name(void);
uint64_t sched_current_space(void);

/* Sleep until thread `id` has ended. */
void sched_wait(uint32_t id);

/* Sleep until thread `id` has ended, the running thread is asked to end,
 * or `ticks` timer ticks pass (WAIT_FOREVER, kernel/sched/waitq.h: no limit);
 * whether it ended. Woken by the end itself, not by polling. */
bool sched_wait_end(uint32_t id, uint64_t ticks);

/* For a thread that waits for a thread's end and for something else at
 * once: wait_prepare() on the queue woken when any thread ends, and
 * wait_finish(). See kernel/sched/waitq.h. */
void sched_wait_also_ended(void);
void sched_wait_also_ended_finish(void);

/* For kernel/sched/waitq.c: clear the running thread's wake-up flag; sleep up to
 * `ticks` unless sched_wake() came since. */
void sched_wait_prepare(void);
void sched_sleep_unless_woken(uint64_t ticks);

/*
 * Ask thread `id` to end. A user program ends the next time it would
 * return to user mode (after a system call or an interrupt), so that it
 * never dies holding a lock in the kernel; a sleeping one is woken.
 */
void sched_request_exit(uint32_t id);

/* Wake thread `id` now if it sleeps; for interrupt handlers too. If it is
 * not sleeping, its next sched_sleep_unless_woken() (a wait queue's sleep)
 * returns at once, so a wake-up just before a sleep is not lost; a plain
 * sched_sleep() ignores that. Whether thread `id` exists. */
bool sched_wake(uint32_t id);

/* Whether the running thread has been asked to end. */
bool sched_exit_requested(void);

/* Fill `out` with up to `max` live threads, by id; returns how many. */
size_t sched_list(struct sched_info *out, size_t max);

/* Called by the timer interrupt on every tick. */
void sched_tick(void);

/* Called as an interrupt returns, with interrupts disabled: switch threads
 * if the running one's time is up. */
void sched_irq_exit(void);

/* Context switches since boot. */
uint64_t sched_switch_count(void);

/* Boot test: two threads share the CPU, sleep and exit. Panics on failure. */
void sched_self_test(void);

#endif /* AUREON_KERNEL_SCHED_H */
