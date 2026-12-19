/*
 * kernel/pipe.c - Pipes between programs. See pipe.h.
 */
#include "kernel/pipe.h"

#include "arch/x86_64/cpu.h"
#include "kernel/console.h"
#include "kernel/panic.h"
#include "kernel/sched.h"
#include "lib/byte_queue.h"
#include "mm/kheap.h"

struct pipe {
    struct byte_queue queue;
    uint32_t readers, writers;
};

static size_t pipes_in_use;

struct pipe *pipe_create(void)
{
    struct pipe *p = kmalloc(sizeof *p);
    if (p == NULL) {
        return NULL;
    }
    byte_queue_init(&p->queue);
    p->readers = 1;
    p->writers = 1;
    const bool enabled = cpu_interrupts_save();
    pipes_in_use++;
    cpu_interrupts_restore(enabled);
    return p;
}

void pipe_hold(struct pipe *p, bool writer)
{
    const bool enabled = cpu_interrupts_save();
    if (writer) {
        p->writers++;
    } else {
        p->readers++;
    }
    cpu_interrupts_restore(enabled);
}

void pipe_release(struct pipe *p, bool writer)
{
    const bool enabled = cpu_interrupts_save();
    uint32_t *count = writer ? &p->writers : &p->readers;
    if (*count == 0) {
        panic("pipe_release: an end closed more often than opened");
    }
    --*count;
    const bool last = p->readers == 0 && p->writers == 0;
    if (last) {
        pipes_in_use--;
    }
    cpu_interrupts_restore(enabled);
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
        const bool enabled = cpu_interrupts_save();
        const size_t got = byte_queue_pop(&p->queue, buffer, size);
        const bool end = got == 0 && p->writers == 0;
        cpu_interrupts_restore(enabled);
        if (got > 0 || end) {
            return (int64_t)got;
        }
        if (sched_exit_requested()) {
            return PIPE_STOPPED;
        }
        sched_sleep(1);
    }
}

int64_t pipe_write(struct pipe *p, const void *data, size_t size)
{
    const uint8_t *bytes = data;
    size_t done = 0;
    while (done < size) {
        const bool enabled = cpu_interrupts_save();
        const bool broken = p->readers == 0;
        const size_t put = broken ? 0 : byte_queue_push(&p->queue, bytes + done, size - done);
        cpu_interrupts_restore(enabled);
        if (broken) {
            return done > 0 ? (int64_t)done : PIPE_BROKEN;
        }
        done += put;
        if (done < size) {
            if (sched_exit_requested()) {
                return done > 0 ? (int64_t)done : PIPE_STOPPED;
            }
            sched_sleep(1);
        }
    }
    return (int64_t)size;
}

bool pipe_poll(struct pipe *p, uint8_t *byte, bool *end)
{
    const bool enabled = cpu_interrupts_save();
    const bool got = byte_queue_pop(&p->queue, byte, 1) == 1;
    *end = !got && p->writers == 0;
    cpu_interrupts_restore(enabled);
    return got;
}

size_t pipe_count(void)
{
    return pipes_in_use;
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
    pipe_release(test_pipe, true);
    writer_done = 1;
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
