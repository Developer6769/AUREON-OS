/*
 * mm/heap.h - General-purpose memory allocator (the kernel heap's core).
 *
 * Memory comes in chunks of whole pages from a grow callback (in the kernel,
 * vmm_alloc_pages()) and is split into blocks:
 *
 *   chunk: [chunk header][block][block]...[block][end marker]
 *   block: [header: size and flags, check value][payload ...]
 *
 * - Every block starts with a 16-byte header, so payloads are 16-byte
 *   aligned. The header holds the block size, a "used" flag and a "previous
 *   block used" flag, plus a check value derived from the header's own
 *   address and contents. A header overwritten by a buffer overflow, or a
 *   pointer that is not the start of an allocation, fails the check.
 * - Free blocks also hold free-list links and end with a copy of their size
 *   (a footer), so freeing merges with a free block on either side: two free
 *   blocks are never adjacent. The end marker is a used block of size 0, so
 *   merging never runs past the end of a chunk.
 * - Allocation is first fit over a LIFO free list; a block with enough left
 *   over is split. When nothing fits, the heap grows by a chunk of at least
 *   `min_chunk_pages`. A chunk that becomes entirely free is handed back to
 *   the release callback, unless it is the last one.
 *
 * Pure code with no hardware access, also built into host unit tests. Not
 * thread-safe.
 */
#ifndef AUREON_MM_HEAP_H
#define AUREON_MM_HEAP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define HEAP_ALIGNMENT 16u
#define HEAP_PAGE_SIZE 4096u

/* Return `pages` fresh pages (page-aligned), or NULL if there are none. */
typedef void *(*heap_grow_fn)(size_t pages, void *context);
/* Take back `pages` pages that grow returned at `base`. */
typedef void (*heap_release_fn)(void *base, size_t pages, void *context);

struct heap_chunk;
struct heap_block;

struct heap {
    heap_grow_fn grow;
    heap_release_fn release; /* may be NULL: chunks are then kept */
    void *context;
    size_t min_chunk_pages;
    struct heap_chunk *chunks;
    struct heap_block *free_list;
    size_t chunk_count;
    size_t chunk_bytes; /* total size of all chunks */
    size_t used_bytes;  /* size of all used blocks, headers included */
    size_t allocation_count;
};

enum heap_result {
    HEAP_OK,
    HEAP_NOT_A_HEAP_POINTER, /* misaligned, or not inside any chunk */
    HEAP_CORRUPT_HEADER,     /* the header's check value or size is wrong */
    HEAP_DOUBLE_FREE,        /* a valid header, but the block is already free */
};

/* Set up an empty heap; no memory is taken until the first allocation. */
void heap_init(struct heap *heap, heap_grow_fn grow, heap_release_fn release, void *context,
               size_t min_chunk_pages);

/*
 * Allocate at least `size` bytes, 16-byte aligned, contents undefined.
 * Returns NULL for size 0, or if the heap cannot grow enough.
 */
void *heap_alloc(struct heap *heap, size_t size);

/*
 * Free an allocation. NULL is ignored. On any result other than HEAP_OK,
 * nothing was changed. What it held is overwritten with 0xdf bytes, so that a
 * pointer read from it later is invalid.
 */
enum heap_result heap_free(struct heap *heap, void *pointer);

/* Walk every chunk and the free list and check that all of the structure
 * and the counters agree. Returns false at the first inconsistency. */
bool heap_check(const struct heap *heap);

/* A short description of `result`, for panic messages. */
const char *heap_result_name(enum heap_result result);

#endif /* AUREON_MM_HEAP_H */
