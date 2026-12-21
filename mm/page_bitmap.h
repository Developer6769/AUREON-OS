/*
 * mm/page_bitmap.h - One bit per physical page: 1 = used, 0 = free.
 *
 * The bookkeeping half of the physical memory manager, kept free of any
 * hardware or bootloader dependency so it can be unit-tested on the host.
 * The caller provides the storage. Pages are identified by index (physical
 * address / page size); the bitmap knows nothing about addresses.
 *
 * Not thread-safe: the caller locks (mm/pmm.c holds pmm_lock).
 */
#ifndef AUREON_MM_PAGE_BITMAP_H
#define AUREON_MM_PAGE_BITMAP_H

#include <stdbool.h>
#include <stdint.h>

#define PAGE_BITMAP_BITS_PER_WORD 64u

/* Words of storage needed to track `page_count` pages. */
#define PAGE_BITMAP_WORDS(page_count)                                                              \
    (((page_count) + PAGE_BITMAP_BITS_PER_WORD - 1) / PAGE_BITMAP_BITS_PER_WORD)

/* Returned by page_bitmap_alloc() when no page is free. */
#define PAGE_BITMAP_NONE UINT64_MAX

struct page_bitmap {
    uint64_t *words;      /* PAGE_BITMAP_WORDS(page_count) words */
    uint64_t page_count;  /* pages tracked */
    uint64_t free_count;  /* pages currently free */
    uint64_t search_hint; /* no free page below this index */
};

/*
 * Start tracking `page_count` pages in `words`, all of them used. The caller
 * then frees the ranges that are really available. Bits past page_count in
 * the last word are also set, so they can never be handed out.
 */
void page_bitmap_init(struct page_bitmap *bitmap, uint64_t *words, uint64_t page_count);

/*
 * Mark `count` pages starting at `first` free / used. Ranges are clipped to
 * the pages tracked; pages already in the requested state are left alone,
 * and free_count stays exact either way.
 */
void page_bitmap_free_range(struct page_bitmap *bitmap, uint64_t first, uint64_t count);
void page_bitmap_reserve_range(struct page_bitmap *bitmap, uint64_t first, uint64_t count);

/* Mark the lowest-numbered free page used and return its index, or
 * PAGE_BITMAP_NONE if every page is in use. */
uint64_t page_bitmap_alloc(struct page_bitmap *bitmap);

/* Mark the lowest run of `count` free pages in a row used and return its
 * first page's index, or PAGE_BITMAP_NONE if there is no such run (or
 * count is 0). For devices that need contiguous memory. */
uint64_t page_bitmap_alloc_range(struct page_bitmap *bitmap, uint64_t count);

/*
 * Mark one page free. Returns false, changing nothing, if `page` is out of
 * range or already free: a double free is a bug the caller should report.
 */
bool page_bitmap_free(struct page_bitmap *bitmap, uint64_t page);

/* True if `page` is tracked and in use. Out-of-range pages count as used. */
bool page_bitmap_is_used(const struct page_bitmap *bitmap, uint64_t page);

#endif /* AUREON_MM_PAGE_BITMAP_H */
