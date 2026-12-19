/*
 * mm/kheap.c - The kernel heap. See kheap.h.
 */
#include "mm/kheap.h"

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/spinlock.h"
#include "kernel/console.h"
#include "kernel/panic.h"
#include "lib/format.h"
#include "mm/heap.h"
#include "mm/vmm.h"

#include <stdint.h>

/* Guards what follows against other threads and other CPUs. */
static struct spinlock heap_lock = SPINLOCK_INIT("heap: lock taken twice on one CPU");

static struct heap kernel_heap;
static bool initialized;

static void *grow(size_t pages, void *context)
{
    (void)context;
    if (pages > UINT32_MAX) {
        return NULL;
    }
    return (void *)(uintptr_t)vmm_alloc_pages((unsigned int)pages);
}

static void release(void *base, size_t pages, void *context)
{
    (void)context;
    vmm_free_pages((uint64_t)(uintptr_t)base, (unsigned int)pages);
}

void kheap_init(void)
{
    heap_init(&kernel_heap, grow, release, NULL, KHEAP_CHUNK_PAGES);
    initialized = true;
}

void *kmalloc(size_t size)
{
    if (!initialized) {
        panic("kmalloc: the heap is not initialized");
    }
    /* Threads share the heap: one change at a time. */
    const bool enabled = spin_lock_irqsave(&heap_lock);
    void *memory = heap_alloc(&kernel_heap, size);
    spin_unlock_irqrestore(&heap_lock, enabled);
    return memory;
}

void *kzalloc(size_t size)
{
    unsigned char *memory = kmalloc(size);
    if (memory != NULL) {
        for (size_t i = 0; i < size; i++) {
            memory[i] = 0;
        }
    }
    return memory;
}

void kfree(void *pointer)
{
    const bool enabled = spin_lock_irqsave(&heap_lock);
    const enum heap_result result = heap_free(&kernel_heap, pointer);
    spin_unlock_irqrestore(&heap_lock, enabled);
    switch (result) {
    case HEAP_OK:
        return;
    case HEAP_NOT_A_HEAP_POINTER:
        panic("kfree: not a heap pointer");
    case HEAP_CORRUPT_HEADER:
        panic("kfree: corrupted block header (heap overflow?)");
    case HEAP_DOUBLE_FREE:
        panic("kfree: double free");
    }
    panic("kfree: unexpected result");
}

/* Fill `size` bytes with a pattern based on `seed`, or check it. */
static void fill(unsigned char *memory, size_t size, unsigned char seed)
{
    for (size_t i = 0; i < size; i++) {
        memory[i] = (unsigned char)(seed + i * 7);
    }
}

static bool holds(const unsigned char *memory, size_t size, unsigned char seed)
{
    for (size_t i = 0; i < size; i++) {
        if (memory[i] != (unsigned char)(seed + i * 7)) {
            return false;
        }
    }
    return true;
}

/*
 * Allocate blocks of several sizes, the largest bigger than a chunk so the
 * heap grows a second, larger one; check each is aligned, in the allocation
 * area and keeps its contents; free them out of order and check that the
 * large chunk went back, the heap is empty and consistent, and that
 * kzalloc() zeroes reused memory.
 */
void kheap_self_test(void)
{
    static const size_t sizes[] = {24, 100, 4000, 100000};
    enum { COUNT = sizeof sizes / sizeof sizes[0] };
    unsigned char *blocks[COUNT];

    for (int i = 0; i < COUNT; i++) {
        blocks[i] = kmalloc(sizes[i]);
        const uintptr_t address = (uintptr_t)blocks[i];
        if (blocks[i] == NULL || address % HEAP_ALIGNMENT != 0 || address < VMM_ALLOC_AREA ||
            address >= VMM_ALLOC_AREA + VMM_ALLOC_AREA_SIZE) {
            panic("heap self-test: bad allocation");
        }
        fill(blocks[i], sizes[i], (unsigned char)(i + 1));
    }
    if (kernel_heap.chunk_count != 2 || !heap_check(&kernel_heap)) {
        panic("heap self-test: expected two consistent chunks");
    }
    for (int i = 0; i < COUNT; i++) {
        if (!holds(blocks[i], sizes[i], (unsigned char)(i + 1))) {
            panic("heap self-test: an allocation lost its contents");
        }
    }

    static const int free_order[] = {1, 3, 0, 2};
    for (int i = 0; i < COUNT; i++) {
        kfree(blocks[free_order[i]]);
        if (!heap_check(&kernel_heap)) {
            panic("heap self-test: inconsistent after a free");
        }
    }
    if (kernel_heap.chunk_count != 1 || kernel_heap.allocation_count != 0 ||
        kernel_heap.used_bytes != 0) {
        panic("heap self-test: memory was not given back");
    }

    /* The first block is reused, dirty from the pattern: kzalloc clears it. */
    const unsigned char *zeroed = kzalloc(100);
    if (zeroed != blocks[0]) {
        panic("heap self-test: freed memory was not reused");
    }
    for (size_t i = 0; i < 100; i++) {
        if (zeroed[i] != 0) {
            panic("heap self-test: kzalloc did not zero memory");
        }
    }
    kfree((void *)zeroed);

    char number[FORMAT_DEC_U64_BUFFER_SIZE];
    console_write("[heap] self-test: blocks of 24 to 100000 bytes written, checked and "
                  "freed, large chunk returned, ");
    format_dec_u64(number, sizeof number, kernel_heap.chunk_bytes / 1024);
    console_write(number);
    console_write(" KiB kept\n");
}

struct kheap_stats kheap_stats(void)
{
    return (struct kheap_stats){
        .chunk_bytes = kernel_heap.chunk_bytes,
        .used_bytes = kernel_heap.used_bytes,
        .allocation_count = kernel_heap.allocation_count,
    };
}
