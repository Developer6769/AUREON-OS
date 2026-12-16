/*
 * mm/page_bitmap.c - One bit per physical page. See page_bitmap.h.
 */
#include "mm/page_bitmap.h"

#include <stddef.h>

static uint64_t word_index(uint64_t page)
{
    return page / PAGE_BITMAP_BITS_PER_WORD;
}

static uint64_t bit_mask(uint64_t page)
{
    return 1ull << (page % PAGE_BITMAP_BITS_PER_WORD);
}

void page_bitmap_init(struct page_bitmap *bitmap, uint64_t *words, uint64_t page_count)
{
    const uint64_t word_count = PAGE_BITMAP_WORDS(page_count);

    for (uint64_t i = 0; i < word_count; i++) {
        words[i] = UINT64_MAX;
    }
    bitmap->words = words;
    bitmap->page_count = page_count;
    bitmap->free_count = 0;
    bitmap->search_hint = page_count;
}

/* Clip [first, first + count) to the tracked pages; returns the end. */
static uint64_t clip_end(const struct page_bitmap *bitmap, uint64_t first, uint64_t count)
{
    if (first >= bitmap->page_count) {
        return first;
    }
    /* Written to avoid overflow when first + count exceeds UINT64_MAX. */
    return count > bitmap->page_count - first ? bitmap->page_count : first + count;
}

void page_bitmap_free_range(struct page_bitmap *bitmap, uint64_t first, uint64_t count)
{
    const uint64_t end = clip_end(bitmap, first, count);

    for (uint64_t page = first; page < end; page++) {
        uint64_t *word = &bitmap->words[word_index(page)];
        if (*word & bit_mask(page)) {
            *word &= ~bit_mask(page);
            bitmap->free_count++;
        }
    }
    if (first < end && first < bitmap->search_hint) {
        bitmap->search_hint = first;
    }
}

void page_bitmap_reserve_range(struct page_bitmap *bitmap, uint64_t first, uint64_t count)
{
    const uint64_t end = clip_end(bitmap, first, count);

    for (uint64_t page = first; page < end; page++) {
        uint64_t *word = &bitmap->words[word_index(page)];
        if (!(*word & bit_mask(page))) {
            *word |= bit_mask(page);
            bitmap->free_count--;
        }
    }
}

uint64_t page_bitmap_alloc(struct page_bitmap *bitmap)
{
    if (bitmap->free_count == 0) {
        return PAGE_BITMAP_NONE;
    }

    /* Whole words at a time: a word of all ones has no free page. */
    const uint64_t word_count = PAGE_BITMAP_WORDS(bitmap->page_count);
    for (uint64_t w = word_index(bitmap->search_hint); w < word_count; w++) {
        const uint64_t word = bitmap->words[w];
        if (word == UINT64_MAX) {
            continue;
        }
        /* Lowest clear bit. Bits past page_count are always set (see
         * page_bitmap_init), so this is a tracked page. */
        const uint64_t page = w * PAGE_BITMAP_BITS_PER_WORD + (uint64_t)__builtin_ctzll(~word);
        bitmap->words[w] |= bit_mask(page);
        bitmap->free_count--;
        bitmap->search_hint = page + 1;
        return page;
    }

    /* free_count says a page is free, so the search cannot fail. If it
     * does, the bitmap is corrupt: report exhaustion rather than guess. */
    return PAGE_BITMAP_NONE;
}

bool page_bitmap_free(struct page_bitmap *bitmap, uint64_t page)
{
    if (page >= bitmap->page_count || !(bitmap->words[word_index(page)] & bit_mask(page))) {
        return false;
    }
    bitmap->words[word_index(page)] &= ~bit_mask(page);
    bitmap->free_count++;
    if (page < bitmap->search_hint) {
        bitmap->search_hint = page;
    }
    return true;
}

uint64_t page_bitmap_alloc_range(struct page_bitmap *bitmap, uint64_t count)
{
    if (count == 0 || count > bitmap->free_count) {
        return PAGE_BITMAP_NONE;
    }
    uint64_t run = 0;
    for (uint64_t page = 0; page < bitmap->page_count; page++) {
        /* A whole word in use: skip it. */
        if (page % PAGE_BITMAP_BITS_PER_WORD == 0 &&
            bitmap->words[word_index(page)] == UINT64_MAX) {
            run = 0;
            page += PAGE_BITMAP_BITS_PER_WORD - 1;
            continue;
        }
        if (page_bitmap_is_used(bitmap, page)) {
            run = 0;
            continue;
        }
        if (++run == count) {
            const uint64_t first = page + 1 - count;
            page_bitmap_reserve_range(bitmap, first, count);
            return first;
        }
    }
    return PAGE_BITMAP_NONE;
}

bool page_bitmap_is_used(const struct page_bitmap *bitmap, uint64_t page)
{
    return page >= bitmap->page_count || (bitmap->words[word_index(page)] & bit_mask(page)) != 0;
}
