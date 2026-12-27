/*
 * kernel/sched/waitq.c - Wait queues. See waitq.h.
 */
#include "kernel/sched/waitq.h"

#include "arch/x86_64/cpu.h"
#include "drivers/timer/pit.h"
#include "kernel/panic.h"
#include "kernel/sched/sched.h"
#include "kernel/ui/console.h"
#include "lib/format.h"

struct wait_queue input_wait = WAIT_QUEUE_INIT("input_wait: lock taken twice on one CPU");

void wait_queue_init(struct wait_queue *q, const char *name)
{
    *q = (struct wait_queue)WAIT_QUEUE_INIT(name);
}

void wait_prepare(struct wait_queue *q)
{
    const uint32_t self = sched_current_id();
    sched_wait_prepare(); /* first: a wake-up after listing must count */
    uint32_t stale[WAIT_LIST_CAPACITY];
    uint32_t n = 0;
    const bool enabled = spin_lock_irqsave(&q->lock);
    if (!wait_list_add(&q->waiting, self)) {
        /* Full of ids of threads that ended while listed: wake all (some
         * may still wait; to them it is a spurious wake-up) and start over. */
        n = wait_list_take_all(&q->waiting, stale);
        wait_list_add(&q->waiting, self);
    }
    spin_unlock_irqrestore(&q->lock, enabled);
    for (uint32_t i = 0; i < n; i++) {
        sched_wake(stale[i]);
    }
}

void wait_sleep(uint64_t ticks)
{
    sched_sleep_unless_woken(ticks);
}

void wait_finish(struct wait_queue *q)
{
    const uint32_t self = sched_current_id();
    const bool enabled = spin_lock_irqsave(&q->lock);
    wait_list_remove(&q->waiting, self);
    spin_unlock_irqrestore(&q->lock, enabled);
}

size_t wait_wake_all(struct wait_queue *q)
{
    uint32_t ids[WAIT_LIST_CAPACITY];
    const bool enabled = spin_lock_irqsave(&q->lock);
    const uint32_t n = wait_list_take_all(&q->waiting, ids);
    spin_unlock_irqrestore(&q->lock, enabled);
    for (uint32_t i = 0; i < n; i++) {
        sched_wake(ids[i]);
    }
    return n;
}

bool wait_wake_one(struct wait_queue *q)
{
    for (;;) {
        uint32_t id;
        const bool enabled = spin_lock_irqsave(&q->lock);
        const bool any = wait_list_take_first(&q->waiting, &id);
        spin_unlock_irqrestore(&q->lock, enabled);
        if (!any) {
            return false;
        }
        if (sched_wake(id)) {
            return true;
        }
        /* It ended while listed: the next one. */
    }
}

/* ---- Self-test ----------------------------------------------------------
 *
 * Each part waits with WAIT_FOREVER, so a lost wake-up stalls it; the test
 * waits for its threads with a time limit and panics if they stall. Random
 * spins (from the seed) move each wake-up around the waiter's check and
 * sleep: before the listing, between listing and check, between check and
 * sleep, and after.
 */

#define TEST_HANDOFFS    2000
#define TEST_ITEMS       1000 /* per producer */
#define TEST_PRODUCERS   3
#define TEST_CONSUMERS   3
#define TEST_LIMIT_TICKS 3000 /* 30 s for a part: far more than it needs */

static uint64_t next_random(uint64_t *state)
{
    uint64_t x = *state;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    *state = x;
    return x;
}

static void jitter(uint64_t *state)
{
    const uint64_t spins = next_random(state) % 256;
    for (uint64_t i = 0; i < spins; i++) {
        cpu_pause();
    }
}

struct test_thread {
    unsigned int me;
    uint64_t random;
};

/* Ping-pong: each waits for its turn on its own queue, then hands it on. */
static struct wait_queue turn_queue[2];
static volatile uint32_t turn;

static void ping(void *argument)
{
    struct test_thread *t = argument;
    for (unsigned int i = 0; i < TEST_HANDOFFS; i++) {
        for (;;) {
            wait_prepare(&turn_queue[t->me]);
            if (__atomic_load_n(&turn, __ATOMIC_ACQUIRE) == t->me) {
                break;
            }
            jitter(&t->random); /* the other may hand over right here */
            wait_sleep(WAIT_FOREVER);
        }
        wait_finish(&turn_queue[t->me]);
        jitter(&t->random);
        __atomic_store_n(&turn, 1 - t->me, __ATOMIC_RELEASE);
        if (next_random(&t->random) & 1) {
            wait_wake_all(&turn_queue[1 - t->me]);
        } else {
            wait_wake_one(&turn_queue[1 - t->me]);
        }
    }
}

/* Producers and consumers: several waiters on one queue, woken one at a
 * time from several CPUs. */
static struct wait_queue items_queue;
static struct spinlock items_lock = SPINLOCK_INIT("waitq test: items lock taken twice");
static uint32_t items, consumed, taken_by[TEST_CONSUMERS];

static void produce(void *argument)
{
    struct test_thread *t = argument;
    for (unsigned int i = 0; i < TEST_ITEMS; i++) {
        const bool enabled = spin_lock_irqsave(&items_lock);
        items++;
        spin_unlock_irqrestore(&items_lock, enabled);
        jitter(&t->random);
        wait_wake_one(&items_queue);
    }
}

static void consume(void *argument)
{
    struct test_thread *t = argument;
    for (;;) {
        wait_prepare(&items_queue);
        const bool enabled = spin_lock_irqsave(&items_lock);
        const bool got = items > 0;
        if (got) {
            items--;
            consumed++;
            taken_by[t->me]++;
        }
        const bool all = consumed == TEST_PRODUCERS * TEST_ITEMS;
        spin_unlock_irqrestore(&items_lock, enabled);
        if (all) {
            wait_finish(&items_queue);
            wait_wake_all(&items_queue); /* the others leave too */
            return;
        }
        if (!got) {
            jitter(&t->random);
            wait_sleep(WAIT_FOREVER);
        }
    }
}

/* A waiter nobody wakes, ended by sched_kill(). */
static struct wait_queue never_queue;

static void wait_for_ever(void *argument)
{
    (void)argument;
    for (;;) {
        wait_prepare(&never_queue);
        if (sched_exit_requested()) {
            break;
        }
        wait_sleep(WAIT_FOREVER);
    }
    wait_finish(&never_queue);
}

static void must_end(uint32_t id, const char *what)
{
    if (id == 0) {
        panic("wait queue self-test: cannot start a thread");
    }
    if (!sched_wait_end(id, TEST_LIMIT_TICKS)) {
        panic(what);
    }
}

void waitq_self_test(uint64_t seed)
{
    const unsigned int cpus = sched_active_cpus();
    static struct test_thread threads[TEST_PRODUCERS + TEST_CONSUMERS];
    uint64_t random = seed * 0x9e3779b97f4a7c15ull + 1;
    for (size_t i = 0; i < sizeof threads / sizeof threads[0]; i++) {
        threads[i].random = next_random(&random) | 1;
    }

    wait_queue_init(&turn_queue[0], "waitq test: turn 0 lock taken twice");
    wait_queue_init(&turn_queue[1], "waitq test: turn 1 lock taken twice");
    turn = 0;
    threads[0].me = 0;
    threads[1].me = 1;
    const uint32_t a = sched_spawn_on(0, "wq-ping", ping, &threads[0]);
    const uint32_t b = sched_spawn_on(1 % cpus, "wq-pong", ping, &threads[1]);
    must_end(a, "wait queue self-test: a hand-off stalled (a wake-up was lost)");
    must_end(b, "wait queue self-test: a hand-off stalled (a wake-up was lost)");

    wait_queue_init(&items_queue, "waitq test: items queue lock taken twice");
    items = consumed = 0;
    uint32_t ids[TEST_PRODUCERS + TEST_CONSUMERS];
    for (unsigned int i = 0; i < TEST_CONSUMERS; i++) {
        threads[i].me = i;
        taken_by[i] = 0;
        ids[i] = sched_spawn_on((i + 1) % cpus, "wq-consumer", consume, &threads[i]);
    }
    for (unsigned int i = 0; i < TEST_PRODUCERS; i++) {
        struct test_thread *t = &threads[TEST_CONSUMERS + i];
        ids[TEST_CONSUMERS + i] = sched_spawn_on((i + 2) % cpus, "wq-producer", produce, t);
    }
    for (unsigned int i = 0; i < TEST_PRODUCERS + TEST_CONSUMERS; i++) {
        must_end(ids[i], "wait queue self-test: producers and consumers stalled (a wake-up was "
                         "lost)");
    }
    uint32_t total = 0;
    for (unsigned int i = 0; i < TEST_CONSUMERS; i++) {
        total += taken_by[i];
    }
    if (consumed != TEST_PRODUCERS * TEST_ITEMS || items != 0 || total != consumed) {
        panic("wait queue self-test: items lost or taken twice");
    }

    wait_queue_init(&never_queue, "waitq test: never queue lock taken twice");
    const uint32_t forever = sched_spawn_on(1 % cpus, "wq-forever", wait_for_ever, NULL);
    if (forever == 0) {
        panic("wait queue self-test: cannot start a thread");
    }
    for (uint64_t start = pit_ticks(); never_queue.waiting.count == 0;) {
        if (pit_ticks() - start > TEST_LIMIT_TICKS) {
            panic("wait queue self-test: the waiter never waited");
        }
        sched_yield();
    }
    if (!sched_kill(forever)) {
        panic("wait queue self-test: cannot kill the waiter");
    }
    must_end(forever, "wait queue self-test: a killed waiter did not end");
    if (never_queue.waiting.count != 0) {
        panic("wait queue self-test: a killed waiter stayed listed");
    }

    char number[FORMAT_DEC_U64_BUFFER_SIZE];
    console_write("[waitq] self-test (seed ");
    format_dec_u64(number, sizeof number, seed);
    console_write(number);
    console_write("): 4000 hand-offs between two threads, 3000 items from 3 producers to 3 "
                  "consumers on ");
    format_dec_u64(number, sizeof number, cpus);
    console_write(number);
    console_write(" CPUs; a killed waiter ended; no wake-up lost\n");
}
