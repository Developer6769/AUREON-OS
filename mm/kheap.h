/*
 * mm/kheap.h - The kernel heap: kmalloc() and kfree().
 *
 * Built on mm/heap.c. The heap grows by chunks of at least KHEAP_CHUNK_PAGES
 * from vmm_alloc_pages(), so every chunk has an unmapped guard page below
 * it, and a chunk that becomes entirely free goes back to the VMM (except
 * the last one). Usable once the kernel's page tables are in use. Safe
 * from any thread on any CPU: every call takes the heap's spinlock, with
 * interrupts off; not from an interrupt handler that may have interrupted
 * a heap call on the same CPU (the lock would be taken twice: a panic).
 */
#ifndef AUREON_MM_KHEAP_H
#define AUREON_MM_KHEAP_H

#include <stddef.h>

#define KHEAP_CHUNK_PAGES 16u /* 64 KiB */

/* Set up the heap. Takes no memory until the first allocation. */
void kheap_init(void);

/* Allocate `size` bytes, 16-byte aligned, contents undefined. Returns NULL
 * for size 0 or when out of memory. */
void *kmalloc(size_t size);

/* Like kmalloc(), but the memory is zeroed. */
void *kzalloc(size_t size);

/* Free memory from kmalloc()/kzalloc(). NULL is ignored. Panics on a
 * pointer that is not a live allocation or on a corrupted block header. */
void kfree(void *pointer);

struct kheap_stats {
    size_t chunk_bytes;      /* memory the heap holds, from vmm_alloc_pages() */
    size_t used_bytes;       /* in live allocations, block headers included */
    size_t allocation_count; /* live allocations */
};

/* The heap's current size and use. */
struct kheap_stats kheap_stats(void);

/* Exercise the heap at boot and print a line on success; panics otherwise. */
void kheap_self_test(void);

#endif /* AUREON_MM_KHEAP_H */
