/*
 * mm/va_range.h - Allocator for ranges of kernel virtual address space.
 *
 * Hands out page-aligned address ranges from one fixed area. It only does
 * the bookkeeping: what is mapped there is up to the caller (mm/vmm.c).
 *
 * Free space is kept as a sorted array of non-overlapping, non-adjacent free
 * ranges in caller-provided storage, since there is no heap to grow it.
 * Allocation is first fit from the lowest address; freeing merges with the
 * neighbouring free ranges. Freeing in the middle of free space can need
 * one more array entry; if the array is full, the free is refused rather
 * than losing track of the range.
 *
 * Pure bookkeeping with no hardware access, also built into host unit tests.
 * Not thread-safe: the caller locks (mm/vmm.c holds vmm_lock).
 */
#ifndef AUREON_MM_VA_RANGE_H
#define AUREON_MM_VA_RANGE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define VA_RANGE_PAGE_SIZE 4096u

/* Returned by va_range_alloc() when no free range is large enough. */
#define VA_RANGE_NONE 0u

struct va_free_range {
    uint64_t start;
    uint64_t size; /* bytes, a non-zero multiple of VA_RANGE_PAGE_SIZE */
};

struct va_range_allocator {
    struct va_free_range *ranges; /* sorted by start */
    size_t capacity;
    size_t count;
    uint64_t area_start;
    uint64_t area_end; /* exclusive */
    uint64_t free_bytes;
};

/*
 * Manage the area [start, start + size), all free. `start` and `size` must be
 * page-aligned, `start` non-zero, the area must not wrap around, and
 * `capacity` must be at least 1. Returns false, leaving `allocator` unusable,
 * otherwise.
 */
bool va_range_init(struct va_range_allocator *allocator, struct va_free_range *storage,
                   size_t capacity, uint64_t start, uint64_t size);

/* Allocate `size` bytes (a non-zero multiple of the page size) at the
 * lowest address that fits. Returns the start, or VA_RANGE_NONE. */
uint64_t va_range_alloc(struct va_range_allocator *allocator, uint64_t size);

/*
 * Return [start, start + size) to the free space. Returns false, changing
 * nothing, if the range is unaligned, empty, outside the area, overlaps
 * free space (a double free, or a range never allocated), or would need an
 * array entry when none is left.
 */
bool va_range_free(struct va_range_allocator *allocator, uint64_t start, uint64_t size);

#endif /* AUREON_MM_VA_RANGE_H */
