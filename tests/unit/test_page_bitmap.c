/*
 * tests/unit/test_page_bitmap.c - Host tests for mm/page_bitmap.c.
 *
 * Storage is heap-allocated with the exact size PAGE_BITMAP_WORDS() gives,
 * so AddressSanitizer catches any access past the last word.
 */
#include "mm/page_bitmap.h"
#include "unit_test.h"

#include <stdlib.h>

static uint64_t *make_storage(uint64_t page_count)
{
    uint64_t *words = malloc(PAGE_BITMAP_WORDS(page_count) * sizeof *words);
    if (words == NULL) {
        abort();
    }
    return words;
}

static void test_starts_all_used(void)
{
    struct page_bitmap bitmap;
    uint64_t *words = make_storage(100);

    page_bitmap_init(&bitmap, words, 100);
    CHECK_EQ(bitmap.free_count, 0);
    CHECK_EQ(page_bitmap_alloc(&bitmap), PAGE_BITMAP_NONE);
    CHECK_EQ(page_bitmap_is_used(&bitmap, 0), true);
    CHECK_EQ(page_bitmap_is_used(&bitmap, 99), true);
    free(words);
}

static void test_alloc_lowest_first_until_exhausted(void)
{
    struct page_bitmap bitmap;
    uint64_t *words = make_storage(10);

    page_bitmap_init(&bitmap, words, 10);
    page_bitmap_free_range(&bitmap, 3, 4); /* pages 3-6 */
    CHECK_EQ(bitmap.free_count, 4);
    CHECK_EQ(page_bitmap_alloc(&bitmap), 3);
    CHECK_EQ(page_bitmap_alloc(&bitmap), 4);
    CHECK_EQ(page_bitmap_alloc(&bitmap), 5);
    CHECK_EQ(page_bitmap_alloc(&bitmap), 6);
    CHECK_EQ(page_bitmap_alloc(&bitmap), PAGE_BITMAP_NONE);
    CHECK_EQ(bitmap.free_count, 0);
    free(words);
}

static void test_free_and_reuse(void)
{
    struct page_bitmap bitmap;
    uint64_t *words = make_storage(200);

    page_bitmap_init(&bitmap, words, 200);
    page_bitmap_free_range(&bitmap, 0, 200);
    for (uint64_t i = 0; i < 150; i++) {
        CHECK_EQ(page_bitmap_alloc(&bitmap), i);
    }
    /* A freed page below the search position is found again first. */
    CHECK_EQ(page_bitmap_free(&bitmap, 70), true);
    CHECK_EQ(page_bitmap_is_used(&bitmap, 70), false);
    CHECK_EQ(page_bitmap_alloc(&bitmap), 70);
    CHECK_EQ(page_bitmap_alloc(&bitmap), 150);
    CHECK_EQ(bitmap.free_count, 49);
    free(words);
}

static void test_double_free_and_out_of_range(void)
{
    struct page_bitmap bitmap;
    uint64_t *words = make_storage(64);

    page_bitmap_init(&bitmap, words, 64);
    page_bitmap_free_range(&bitmap, 10, 1);
    CHECK_EQ(page_bitmap_free(&bitmap, 10), false); /* already free */
    CHECK_EQ(page_bitmap_free(&bitmap, 64), false); /* past the end */
    CHECK_EQ(page_bitmap_free(&bitmap, UINT64_MAX), false);
    CHECK_EQ(bitmap.free_count, 1);
    CHECK_EQ(page_bitmap_is_used(&bitmap, 64), true);
    free(words);
}

static void test_partial_last_word_is_never_allocated(void)
{
    /* 70 pages: the second word tracks 6 pages, its other 58 bits are padding. */
    struct page_bitmap bitmap;
    uint64_t *words = make_storage(70);

    page_bitmap_init(&bitmap, words, 70);
    page_bitmap_free_range(&bitmap, 0, 70);
    CHECK_EQ(bitmap.free_count, 70);
    for (uint64_t i = 0; i < 70; i++) {
        CHECK_EQ(page_bitmap_alloc(&bitmap), i);
    }
    CHECK_EQ(page_bitmap_alloc(&bitmap), PAGE_BITMAP_NONE);
    free(words);
}

static void test_ranges_are_clipped_and_counted_exactly(void)
{
    struct page_bitmap bitmap;
    uint64_t *words = make_storage(128);

    page_bitmap_init(&bitmap, words, 128);
    /* Overlapping frees count each page once. */
    page_bitmap_free_range(&bitmap, 0, 10);
    page_bitmap_free_range(&bitmap, 5, 10);
    CHECK_EQ(bitmap.free_count, 15);
    /* Ranges running past the end, or starting there, are clipped. */
    page_bitmap_free_range(&bitmap, 120, 1000);
    CHECK_EQ(bitmap.free_count, 23);
    page_bitmap_free_range(&bitmap, 128, 5);
    page_bitmap_free_range(&bitmap, 100, UINT64_MAX); /* no overflow */
    CHECK_EQ(bitmap.free_count, 43);
    /* Reserving counts only pages that were free. */
    page_bitmap_reserve_range(&bitmap, 8, 4);  /* 8-11, all free */
    page_bitmap_reserve_range(&bitmap, 14, 4); /* 14 free; 15-17 already used */
    CHECK_EQ(bitmap.free_count, 38);
    CHECK_EQ(page_bitmap_is_used(&bitmap, 7), false);
    CHECK_EQ(page_bitmap_is_used(&bitmap, 8), true);
    CHECK_EQ(page_bitmap_is_used(&bitmap, 14), true);
    free(words);
}

static void test_reserve_below_hint_is_skipped(void)
{
    struct page_bitmap bitmap;
    uint64_t *words = make_storage(10);

    page_bitmap_init(&bitmap, words, 10);
    page_bitmap_free_range(&bitmap, 0, 10);
    page_bitmap_reserve_range(&bitmap, 0, 3);
    CHECK_EQ(page_bitmap_alloc(&bitmap), 3);
    free(words);
}

static void test_zero_pages(void)
{
    struct page_bitmap bitmap;

    page_bitmap_init(&bitmap, NULL, 0);
    page_bitmap_free_range(&bitmap, 0, 10);
    CHECK_EQ(bitmap.free_count, 0);
    CHECK_EQ(page_bitmap_alloc(&bitmap), PAGE_BITMAP_NONE);
    CHECK_EQ(page_bitmap_free(&bitmap, 0), false);
}

static void test_alloc_range(void)
{
    struct page_bitmap bitmap;
    uint64_t *words = make_storage(200);
    page_bitmap_init(&bitmap, words, 200);
    page_bitmap_free_range(&bitmap, 0, 200);
    /* Used: 3, and 64-130 (a whole word, and more). */
    page_bitmap_reserve_range(&bitmap, 3, 1);
    page_bitmap_reserve_range(&bitmap, 64, 67);
    const uint64_t free_before = bitmap.free_count;

    CHECK_EQ(page_bitmap_alloc_range(&bitmap, 3), 0u);    /* 0-2 */
    CHECK_EQ(page_bitmap_alloc_range(&bitmap, 5), 4u);    /* 4-8 */
    CHECK_EQ(page_bitmap_alloc_range(&bitmap, 60), 131u); /* 9-63 is only 55 */
    CHECK_EQ(bitmap.free_count, free_before - 68);
    CHECK_EQ(page_bitmap_alloc_range(&bitmap, 55), 9u);
    CHECK_EQ(page_bitmap_alloc_range(&bitmap, 10), PAGE_BITMAP_NONE); /* 191-199 is only 9 */
    CHECK_EQ(page_bitmap_alloc_range(&bitmap, 9), 191u);
    CHECK_EQ(page_bitmap_alloc_range(&bitmap, 0), PAGE_BITMAP_NONE);
    free(words);
}

static void test_alloc_range_none(void)
{
    struct page_bitmap bitmap;
    uint64_t *words = make_storage(100);
    page_bitmap_init(&bitmap, words, 100);
    page_bitmap_free_range(&bitmap, 0, 100);
    for (uint64_t page = 0; page < 100; page += 2) {
        page_bitmap_reserve_range(&bitmap, page, 1); /* every other page */
    }
    CHECK_EQ(page_bitmap_alloc_range(&bitmap, 2), PAGE_BITMAP_NONE);
    CHECK_EQ(page_bitmap_alloc_range(&bitmap, 1), 1u);
    CHECK_EQ(page_bitmap_alloc_range(&bitmap, 51), PAGE_BITMAP_NONE); /* more than are free */
    free(words);
}

int main(void)
{
    test_starts_all_used();
    test_alloc_lowest_first_until_exhausted();
    test_free_and_reuse();
    test_double_free_and_out_of_range();
    test_partial_last_word_is_never_allocated();
    test_ranges_are_clipped_and_counted_exactly();
    test_reserve_below_hint_is_skipped();
    test_zero_pages();
    test_alloc_range();
    test_alloc_range_none();
    UNIT_TEST_MAIN_END("page_bitmap");
}
