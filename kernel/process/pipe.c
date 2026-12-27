/*
 * kernel/process/pipe.c - Pipes between programs. See pipe.h.
 */
#include "kernel/process/pipe.h"

#include "arch/x86_64/spinlock.h"
#include "drivers/timer/pit.h"
#include "kernel/panic.h"
#include "kernel/sched/sched.h"
#include "kernel/sched/waitq.h"
#include "kernel/ui/console.h"
#include "lib/byte_queue.h"
#include "mm/kheap.h"

struct pipe {
    struct spinlock lock; /* guards queue, readers and writers */
    struct byte_queue queue;
    uint32_t readers, writers;
    struct wait_queue readable; /* readers wait here: bytes, or no writer left */
    struct wait_queue writable; /* writers wait here: room, or no reader left */
};

static volatile uint64_t pipes_in_use;

struct pipe *pipe_create(void)
{
    struct pipe *p = kmalloc(sizeof *p);
    if (p == NULL) {
        return NULL;
    }
    byte_queue_init(&p->queue);
    p->readers = 1;
    p->writers = 1;
    p->lock = (struct spinlock)SPINLOCK_INIT("pipe: lock taken twice on one CPU");
    wait_queue_init(&p->readable, "pipe: readable lock taken twice on one CPU");
    wait_queue_init(&p->writable, "pipe: writable lock taken twice on one CPU");
    atomic_fetch_add_u64(&pipes_in_use, 1);
    return p;
}

void pipe_hold(struct pipe *p, bool writer)
{
    const bool enabled = spin_lock_irqsave(&p->lock);
    if (writer) {
        p->writers++;
    } else {
        p->readers++;
    }
    spin_unlock_irqrestore(&p->lock, enabled);
}

void pipe_release(struct pipe *p, bool writer)
{
    const bool enabled = spin_lock_irqsave(&p->lock);
    uint32_t *count = writer ? &p->writers : &p->readers;
    if (*count == 0) {
        panic("pipe_release: an end closed more often than opened");
    }
    --*count;
    const bool last = p->readers == 0 && p->writers == 0;
    if (*count == 0 && !last) {
        /* The last writer gone: readers see the end. The last reader gone:
         * writers fail. Woken with the lock held, so that another release
         * cannot free the pipe meanwhile. */
        wait_wake_all(writer ? &p->readable : &p->writable);
    }
    spin_unlock_irqrestore(&p->lock, enabled);
    if (last) {
        atomic_fetch_add_u64(&pipes_in_use, (uint64_t)-1);
    }
    if (last) {
        kfree(p);
    }
}

int64_t pipe_read(struct pipe *p, void *buffer, size_t size)
{
    if (size == 0) {
        return 0;
    }
    for (;;) {
        wait_prepare(&p->readable); /* before the check: see kernel/sched/waitq.h */
        const bool enabled = spin_lock_irqsave(&p->lock);
        const size_t got = byte_queue_pop(&p->queue, buffer, size);
        const bool end = got == 0 && p->writers == 0;
        spin_unlock_irqrestore(&p->lock, enabled);
        if (got > 0 || end || sched_exit_requested()) {
            wait_finish(&p->readable);
            if (got > 0) {
                wait_wake_all(&p->writable); /* room now */
                return (int64_t)got;
            }
            return end ? 0 : PIPE_STOPPED;
        }
        wait_sleep(WAIT_FOREVER);
    }
}

int64_t pipe_write(struct pipe *p, const void *data, size_t size)
{
    const uint8_t *bytes = data;
    size_t done = 0;
    while (done < size) {
        wait_prepare(&p->writable);
        const bool enabled = spin_lock_irqsave(&p->lock);
        const bool broken = p->readers == 0;
        const size_t put = broken ? 0 : byte_queue_push(&p->queue, bytes + done, size - done);
        spin_unlock_irqrestore(&p->lock, enabled);
        if (put > 0) {
            wait_wake_all(&p->readable);
        }
        done += put;
        if (broken || done == size || sched_exit_requested()) {
            wait_finish(&p->writable);
            if (broken) {
                return done > 0 ? (int64_t)done : PIPE_BROKEN;
            }
            if (done < size) {
                return done > 0 ? (int64_t)done : PIPE_STOPPED;
            }
            break;
        }
        if (put == 0) {
            wait_sleep(WAIT_FOREVER); /* full: until a reader takes some */
        }
    }
    return (int64_t)size;
}

bool pipe_poll(struct pipe *p, uint8_t *byte, bool *end)
{
    const bool enabled = spin_lock_irqsave(&p->lock);
    const bool got = byte_queue_pop(&p->queue, byte, 1) == 1;
    *end = !got && p->writers == 0;
    spin_unlock_irqrestore(&p->lock, enabled);
    if (got) {
        wait_wake_all(&p->writable);
    }
    return got;
}

bool pipe_readable(struct pipe *p)
{
    const bool enabled = spin_lock_irqsave(&p->lock);
    const bool ready = byte_queue_count(&p->queue) > 0 || p->writers == 0;
    spin_unlock_irqrestore(&p->lock, enabled);
    return ready;
}

bool pipe_writable(struct pipe *p)
{
    const bool enabled = spin_lock_irqsave(&p->lock);
    const bool ready = byte_queue_count(&p->queue) < BYTE_QUEUE_CAPACITY || p->readers == 0;
    spin_unlock_irqrestore(&p->lock, enabled);
    return ready;
}

struct wait_queue *pipe_read_queue(struct pipe *p)
{
    return &p->readable;
}

size_t pipe_count(void)
{
    return (size_t)__atomic_load_n(&pipes_in_use, __ATOMIC_SEQ_CST);
}

/* ---- Self-test ---------------------------------------------------------- */

static struct pipe *test_pipe;
static volatile int writer_done;

/* Writes 3 x 4096 bytes, more than the pipe holds: it must wait for the
 * reader, then leaves. */
static void test_writer(void *argument)
{
    (void)argument;
    static uint8_t block[BYTE_QUEUE_CAPACITY];
    for (int round = 0; round < 3; round++) {
        for (size_t i = 0; i < sizeof block; i++) {
            block[i] = (uint8_t)(round * 7 + i);
        }
        if (pipe_write(test_pipe, block, sizeof block) != (int64_t)sizeof block) {
            panic("pipe self-test: a write was cut short");
        }
    }
    writer_done = 1; /* first: the reader may see the end at once */
    pipe_release(test_pipe, true);
}

void pipe_self_test(void)
{
    const size_t before = pipe_count();
    const size_t heap_before = kheap_stats().allocation_count;
    test_pipe = pipe_create();
    if (test_pipe == NULL || sched_spawn("test-pipe", test_writer, NULL) == 0) {
        panic("pipe self-test: cannot start");
    }
    uint8_t chunk[1000];
    size_t total = 0;
    bool in_order = true;
    for (;;) {
        const int64_t got = pipe_read(test_pipe, chunk, sizeof chunk);
        if (got < 0) {
            panic("pipe self-test: a read failed");
        }
        if (got == 0) {
            break; /* the writer left: the end */
        }
        for (int64_t i = 0; i < got; i++, total++) {
            const size_t round = total / BYTE_QUEUE_CAPACITY;
            const size_t at = total % BYTE_QUEUE_CAPACITY;
            in_order &= chunk[i] == (uint8_t)(round * 7 + at);
        }
    }
    if (total != 3 * BYTE_QUEUE_CAPACITY || !in_order || !writer_done) {
        panic("pipe self-test: the bytes did not arrive whole and in order");
    }
    /* No reader left: a write fails instead of waiting for ever. */
    struct pipe *p = pipe_create();
    if (p == NULL) {
        panic("pipe self-test: cannot make a second pipe");
    }
    pipe_release(p, false);
    if (pipe_write(p, "x", 1) != PIPE_BROKEN) {
        panic("pipe self-test: a write with no reader did not fail");
    }
    pipe_release(p, true);
    pipe_release(test_pipe, false);
    if (pipe_count() != before || kheap_stats().allocation_count != heap_before) {
        panic("pipe self-test: a closed pipe was not freed");
    }
    console_write("[pipe] self-test: 12288 bytes through a 4096-byte pipe in order; the end "
                  "seen when the writer left; a write with no reader failed\n");
}

/* ---- Race test (several CPUs, after sched_run_this_cpu() on each) ------- */

#define RACE_LIMIT_TICKS 3000 /* 30 s: far more than a part needs */
#define RACE_BYTES       3000 /* per writer */
#define RACE_THREADS     3

static struct pipe *race_pipe;
static volatile int64_t race_result[RACE_THREADS];
static volatile uint32_t race_count[RACE_THREADS][RACE_THREADS]; /* [reader][writer's byte] */

static void race_read_one(void *argument)
{
    const uintptr_t me = (uintptr_t)argument;
    uint8_t byte;
    race_result[me] = pipe_read(race_pipe, &byte, 1);
}

static void race_write_one(void *argument)
{
    const uintptr_t me = (uintptr_t)argument;
    race_result[me] = pipe_write(race_pipe, "x", 1);
}

/* Until `count` threads are listed on `q`: they wait, or are about to. */
static void race_until_listed(const struct wait_queue *q, uint32_t count)
{
    for (const uint64_t start = pit_ticks(); q->waiting.count < count;) {
        if (pit_ticks() - start > RACE_LIMIT_TICKS) {
            panic("pipe race test: the waiters never waited");
        }
        sched_yield();
    }
}

static void race_must_end(uint32_t id)
{
    if (id == 0 || !sched_wait_end(id, RACE_LIMIT_TICKS)) {
        panic("pipe race test: a waiter was never woken");
    }
}

static void race_writer(void *argument)
{
    const uintptr_t me = (uintptr_t)argument;
    uint8_t block[100];
    for (size_t i = 0; i < sizeof block; i++) {
        block[i] = (uint8_t)me;
    }
    for (int done = 0; done < RACE_BYTES; done += (int)sizeof block) {
        if (pipe_write(race_pipe, block, sizeof block) != (int64_t)sizeof block) {
            panic("pipe race test: a write was cut short");
        }
    }
    pipe_release(race_pipe, true);
}

static void race_reader(void *argument)
{
    const uintptr_t me = (uintptr_t)argument;
    uint8_t chunk[37]; /* odd sizes: reads end mid-block */
    for (;;) {
        const int64_t got = pipe_read(race_pipe, chunk, sizeof chunk);
        if (got <= 0) {
            race_result[me] = got;
            break;
        }
        for (int64_t i = 0; i < got; i++) {
            if (chunk[i] >= RACE_THREADS) {
                panic("pipe race test: a byte no writer wrote");
            }
            race_count[me][chunk[i]]++;
        }
    }
    pipe_release(race_pipe, false);
}

void pipe_race_test(uint64_t seed)
{
    const unsigned int cpus = sched_active_cpus();
    const size_t before = pipe_count();
    uint32_t ids[2 * RACE_THREADS];

    /* Two readers asleep on an empty pipe; the last writer leaves: both
     * see the end. */
    race_pipe = pipe_create();
    if (race_pipe == NULL) {
        panic("pipe race test: cannot make a pipe");
    }
    pipe_hold(race_pipe, false);
    for (uintptr_t i = 0; i < 2; i++) {
        race_result[i] = -99;
        ids[i] = sched_spawn_on((unsigned int)((seed + i) % cpus), "pipe-reader", race_read_one,
                                (void *)i);
    }
    race_until_listed(&race_pipe->readable, 2);
    pipe_release(race_pipe, true);
    race_must_end(ids[0]);
    race_must_end(ids[1]);
    if (race_result[0] != 0 || race_result[1] != 0) {
        panic("pipe race test: a reader did not see the end");
    }
    pipe_release(race_pipe, false);
    pipe_release(race_pipe, false);

    /* Two writers asleep on a full pipe; the last reader leaves: both fail. */
    race_pipe = pipe_create();
    if (race_pipe == NULL) {
        panic("pipe race test: cannot make a pipe");
    }
    static uint8_t fill[BYTE_QUEUE_CAPACITY];
    if (pipe_write(race_pipe, fill, sizeof fill) != (int64_t)sizeof fill) {
        panic("pipe race test: cannot fill the pipe");
    }
    pipe_hold(race_pipe, true);
    for (uintptr_t i = 0; i < 2; i++) {
        race_result[i] = -99;
        ids[i] = sched_spawn_on((unsigned int)((seed + i + 1) % cpus), "pipe-writer",
                                race_write_one, (void *)i);
    }
    race_until_listed(&race_pipe->writable, 2);
    pipe_release(race_pipe, false);
    race_must_end(ids[0]);
    race_must_end(ids[1]);
    if (race_result[0] != PIPE_BROKEN || race_result[1] != PIPE_BROKEN) {
        panic("pipe race test: a writer did not fail when the reader left");
    }
    pipe_release(race_pipe, true);
    pipe_release(race_pipe, true);

    /* Three writers and three readers on several CPUs: every byte arrives
     * once; the readers see the end when the last writer leaves. */
    race_pipe = pipe_create();
    if (race_pipe == NULL) {
        panic("pipe race test: cannot make a pipe");
    }
    for (int i = 1; i < RACE_THREADS; i++) {
        pipe_hold(race_pipe, true);
        pipe_hold(race_pipe, false);
    }
    for (uintptr_t i = 0; i < RACE_THREADS; i++) {
        race_result[i] = -99;
        for (int j = 0; j < RACE_THREADS; j++) {
            race_count[i][j] = 0;
        }
        ids[i] = sched_spawn_on((unsigned int)((seed + i) % cpus), "pipe-reader", race_reader,
                                (void *)i);
        ids[RACE_THREADS + i] = sched_spawn_on((unsigned int)((seed + i + 1) % cpus), "pipe-writer",
                                               race_writer, (void *)i);
    }
    for (int i = 0; i < 2 * RACE_THREADS; i++) {
        race_must_end(ids[i]);
    }
    for (int writer = 0; writer < RACE_THREADS; writer++) {
        uint32_t total = 0;
        for (int reader = 0; reader < RACE_THREADS; reader++) {
            total += race_count[reader][writer];
        }
        if (total != RACE_BYTES) {
            panic("pipe race test: bytes lost or read twice");
        }
    }
    for (int reader = 0; reader < RACE_THREADS; reader++) {
        if (race_result[reader] != 0) {
            panic("pipe race test: a reader did not see the end");
        }
    }
    if (pipe_count() != before) {
        panic("pipe race test: a closed pipe was not freed");
    }
    console_write("[pipe] race test: sleeping readers saw the end, sleeping writers failed when "
                  "the readers left; 3 writers and 3 readers moved 9000 bytes, each once\n");
}
