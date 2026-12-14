/*
 * mm/va_range.c - Allocator for ranges of kernel virtual address space.
 * See va_range.h.
 */
#include "mm/va_range.h"

static bool is_page_aligned(uint64_t value)
{
    return value % VA_RANGE_PAGE_SIZE == 0;
}

static uint64_t range_end(const struct va_free_range *range)
{
    return range->start + range->size;
}

/* Remove entry `index`, shifting the rest down. */
static void remove_entry(struct va_range_allocator *allocator, size_t index)
{
    for (size_t i = index; i + 1 < allocator->count; i++) {
        allocator->ranges[i] = allocator->ranges[i + 1];
    }
    allocator->count--;
}

bool va_range_init(struct va_range_allocator *allocator, struct va_free_range *storage,
                   size_t capacity, uint64_t start, uint64_t size)
{
    allocator->count = 0;
    allocator->free_bytes = 0;
    if (storage == NULL || capacity == 0 || start == VA_RANGE_NONE || size == 0 ||
        !is_page_aligned(start) || !is_page_aligned(size) || size > UINT64_MAX - start) {
        allocator->ranges = NULL;
        allocator->capacity = 0;
        allocator->area_start = 0;
        allocator->area_end = 0;
        return false;
    }
    allocator->ranges = storage;
    allocator->capacity = capacity;
    allocator->area_start = start;
    allocator->area_end = start + size;
    allocator->ranges[0] = (struct va_free_range){.start = start, .size = size};
    allocator->count = 1;
    allocator->free_bytes = size;
    return true;
}

uint64_t va_range_alloc(struct va_range_allocator *allocator, uint64_t size)
{
    if (size == 0 || !is_page_aligned(size)) {
        return VA_RANGE_NONE;
    }
    for (size_t i = 0; i < allocator->count; i++) {
        struct va_free_range *range = &allocator->ranges[i];
        if (range->size < size) {
            continue;
        }
        const uint64_t start = range->start;
        if (range->size == size) {
            remove_entry(allocator, i);
        } else {
            range->start += size;
            range->size -= size;
        }
        allocator->free_bytes -= size;
        return start;
    }
    return VA_RANGE_NONE;
}

bool va_range_free(struct va_range_allocator *allocator, uint64_t start, uint64_t size)
{
    if (size == 0 || !is_page_aligned(start) || !is_page_aligned(size) ||
        start < allocator->area_start || start >= allocator->area_end ||
        size > allocator->area_end - start) {
        return false;
    }
    const uint64_t end = start + size;

    /* Find where the range goes: `next` is the first free range that starts
     * at or after `end`. */
    size_t next = 0;
    while (next < allocator->count && allocator->ranges[next].start < end) {
        next++;
    }
    /* The free range before (if any) must end at or before `start`, and the
     * one at `next` starts at or after `end` by construction. */
    struct va_free_range *before = next > 0 ? &allocator->ranges[next - 1] : NULL;
    if (before != NULL && range_end(before) > start) {
        return false; /* overlaps free space */
    }
    struct va_free_range *after = next < allocator->count ? &allocator->ranges[next] : NULL;

    const bool joins_before = before != NULL && range_end(before) == start;
    const bool joins_after = after != NULL && after->start == end;

    if (joins_before && joins_after) {
        before->size += size + after->size;
        remove_entry(allocator, next);
    } else if (joins_before) {
        before->size += size;
    } else if (joins_after) {
        after->start = start;
        after->size += size;
    } else {
        if (allocator->count == allocator->capacity) {
            return false;
        }
        for (size_t i = allocator->count; i > next; i--) {
            allocator->ranges[i] = allocator->ranges[i - 1];
        }
        allocator->ranges[next] = (struct va_free_range){.start = start, .size = size};
        allocator->count++;
    }
    allocator->free_bytes += size;
    return true;
}
