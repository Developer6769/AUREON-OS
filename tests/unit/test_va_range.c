/*
 * tests/unit/test_va_range.c - Host tests for mm/va_range.c.
 *
 * After every operation, check_invariants() verifies the free list: sorted,
 * inside the area, never overlapping or touching (touching ranges must have
 * been merged), and summing to free_bytes.
 */
#include "mm/va_range.h"
#include "unit_test.h"

#define PAGE  VA_RANGE_PAGE_SIZE
#define BASE  0xffffd00000000000ull
#define PAGES 64u

static void check_invariants(const struct va_range_allocator *a)
{
    uint64_t total = 0;
    for (size_t i = 0; i < a->count; i++) {
        const struct va_free_range *r = &a->ranges[i];
        CHECK_EQ(r->size != 0 && r->size % PAGE == 0, true);
        CHECK_EQ(r->start >= a->area_start && r->start + r->size <= a->area_end, true);
        if (i > 0) {
            /* Strictly after the previous one, with a gap. */
            CHECK_EQ(a->ranges[i - 1].start + a->ranges[i - 1].size < r->start, true);
        }
        total += r->size;
    }
    CHECK_EQ(total, a->free_bytes);
}

static void test_init_rejects_bad_areas(void)
{
    struct va_free_range storage[4];
    struct va_range_allocator a;

    CHECK_EQ(va_range_init(&a, storage, 4, BASE, PAGES * PAGE), true);
    CHECK_EQ(a.free_bytes, PAGES * PAGE);
    CHECK_EQ(va_range_init(&a, storage, 4, BASE + 1, PAGE), false);
    CHECK_EQ(va_range_init(&a, storage, 4, BASE, PAGE + 1), false);
    CHECK_EQ(va_range_init(&a, storage, 4, 0, PAGE), false);
    CHECK_EQ(va_range_init(&a, storage, 4, BASE, 0), false);
    CHECK_EQ(va_range_init(&a, storage, 0, BASE, PAGE), false);
    CHECK_EQ(va_range_init(&a, NULL, 4, BASE, PAGE), false);
    /* An area that would wrap past 2^64. */
    CHECK_EQ(va_range_init(&a, storage, 4, 0xfffffffffffff000ull, 2 * PAGE), false);
    /* An unusable allocator allocates nothing. */
    CHECK_EQ(va_range_alloc(&a, PAGE), VA_RANGE_NONE);
}

static void test_first_fit_and_exhaustion(void)
{
    struct va_free_range storage[4];
    struct va_range_allocator a;

    va_range_init(&a, storage, 4, BASE, PAGES * PAGE);
    CHECK_EQ(va_range_alloc(&a, PAGE), BASE);
    CHECK_EQ(va_range_alloc(&a, 3 * PAGE), BASE + PAGE);
    CHECK_EQ(va_range_alloc(&a, PAGE), BASE + 4 * PAGE);
    check_invariants(&a);
    CHECK_EQ(a.free_bytes, (PAGES - 5) * PAGE);
    /* Too large, unaligned and empty requests fail without side effects. */
    CHECK_EQ(va_range_alloc(&a, PAGES * PAGE), VA_RANGE_NONE);
    CHECK_EQ(va_range_alloc(&a, PAGE + 1), VA_RANGE_NONE);
    CHECK_EQ(va_range_alloc(&a, 0), VA_RANGE_NONE);
    CHECK_EQ(a.free_bytes, (PAGES - 5) * PAGE);
    /* The rest fits exactly, after which nothing is left. */
    CHECK_EQ(va_range_alloc(&a, (PAGES - 5) * PAGE), BASE + 5 * PAGE);
    CHECK_EQ(a.count, 0);
    CHECK_EQ(va_range_alloc(&a, PAGE), VA_RANGE_NONE);
    check_invariants(&a);
}

static void test_free_merges_neighbours(void)
{
    struct va_free_range storage[8];
    struct va_range_allocator a;

    va_range_init(&a, storage, 8, BASE, PAGES * PAGE);
    const uint64_t x = va_range_alloc(&a, 2 * PAGE);
    const uint64_t y = va_range_alloc(&a, 2 * PAGE);
    const uint64_t z = va_range_alloc(&a, 2 * PAGE);
    CHECK_EQ(a.count, 1); /* only the tail is free */

    /* Freeing y leaves a hole: a new entry. */
    CHECK_EQ(va_range_free(&a, y, 2 * PAGE), true);
    CHECK_EQ(a.count, 2);
    check_invariants(&a);
    /* Freeing x joins the hole after it. */
    CHECK_EQ(va_range_free(&a, x, 2 * PAGE), true);
    CHECK_EQ(a.count, 2);
    CHECK_EQ(a.ranges[0].start, BASE);
    CHECK_EQ(a.ranges[0].size, 4 * PAGE);
    check_invariants(&a);
    /* Freeing z bridges the hole and the tail: everything is one range. */
    CHECK_EQ(va_range_free(&a, z, 2 * PAGE), true);
    CHECK_EQ(a.count, 1);
    CHECK_EQ(a.ranges[0].start, BASE);
    CHECK_EQ(a.ranges[0].size, PAGES * PAGE);
    CHECK_EQ(a.free_bytes, PAGES * PAGE);
    check_invariants(&a);
}

static void test_freed_space_is_reused_first(void)
{
    struct va_free_range storage[8];
    struct va_range_allocator a;

    va_range_init(&a, storage, 8, BASE, PAGES * PAGE);
    const uint64_t x = va_range_alloc(&a, 4 * PAGE);
    va_range_alloc(&a, 4 * PAGE);
    CHECK_EQ(va_range_free(&a, x, 4 * PAGE), true);
    /* First fit: a smaller request takes the start of the lowest hole... */
    CHECK_EQ(va_range_alloc(&a, PAGE), BASE);
    /* ...and one too big for what is left of it goes past. */
    CHECK_EQ(va_range_alloc(&a, 4 * PAGE), BASE + 8 * PAGE);
    CHECK_EQ(va_range_alloc(&a, 3 * PAGE), BASE + PAGE);
    check_invariants(&a);
}

static void test_bad_frees_change_nothing(void)
{
    struct va_free_range storage[8];
    struct va_range_allocator a;

    va_range_init(&a, storage, 8, BASE, PAGES * PAGE);
    const uint64_t x = va_range_alloc(&a, 4 * PAGE);
    va_range_alloc(&a, 4 * PAGE);
    CHECK_EQ(va_range_free(&a, x, 4 * PAGE), true);
    const uint64_t free_before = a.free_bytes;

    CHECK_EQ(va_range_free(&a, x, 4 * PAGE), false);               /* double free */
    CHECK_EQ(va_range_free(&a, x + PAGE, PAGE), false);            /* inside free space */
    CHECK_EQ(va_range_free(&a, x + 3 * PAGE, 2 * PAGE), false);    /* half free */
    CHECK_EQ(va_range_free(&a, BASE + 6 * PAGE, 4 * PAGE), false); /* runs into the tail */
    CHECK_EQ(va_range_free(&a, BASE - PAGE, PAGE), false);         /* below the area */
    CHECK_EQ(va_range_free(&a, BASE + PAGES * PAGE, PAGE), false); /* above it */
    CHECK_EQ(va_range_free(&a, BASE + 4 * PAGE, 0), false);
    CHECK_EQ(va_range_free(&a, BASE + 4 * PAGE + 1, PAGE), false);
    CHECK_EQ(va_range_free(&a, BASE + 4 * PAGE, UINT64_MAX - PAGE + 1), false);
    CHECK_EQ(a.free_bytes, free_before);
    check_invariants(&a);
}

static void test_full_array_refuses_a_new_hole(void)
{
    /* Two entries: the tail plus one hole. A second, separate hole cannot be
     * recorded, so that free is refused; a free that merges still works. */
    struct va_free_range storage[2];
    struct va_range_allocator a;

    va_range_init(&a, storage, 2, BASE, PAGES * PAGE);
    uint64_t pages[6];
    for (int i = 0; i < 6; i++) {
        pages[i] = va_range_alloc(&a, PAGE);
    }
    CHECK_EQ(va_range_free(&a, pages[1], PAGE), true);
    CHECK_EQ(va_range_free(&a, pages[3], PAGE), false);
    CHECK_EQ(va_range_free(&a, pages[2], PAGE), true); /* joins pages[1] */
    CHECK_EQ(va_range_free(&a, pages[3], PAGE), true); /* and now pages[3] too */
    CHECK_EQ(a.count, 2);
    check_invariants(&a);
}

static void test_many_operations_keep_invariants(void)
{
    /* A deterministic mix of allocations and frees in varying order. */
    struct va_free_range storage[64];
    struct va_range_allocator a;
    uint64_t starts[32];
    uint64_t sizes[32];

    va_range_init(&a, storage, 64, BASE, 1024 * PAGE);
    for (int i = 0; i < 32; i++) {
        sizes[i] = (uint64_t)(1 + (i * 7) % 5) * PAGE;
        starts[i] = va_range_alloc(&a, sizes[i]);
        CHECK_EQ(starts[i] != VA_RANGE_NONE, true);
    }
    for (int i = 0; i < 32; i += 2) {
        CHECK_EQ(va_range_free(&a, starts[i], sizes[i]), true);
        check_invariants(&a);
    }
    for (int i = 31; i >= 1; i -= 2) {
        CHECK_EQ(va_range_free(&a, starts[i], sizes[i]), true);
        check_invariants(&a);
    }
    CHECK_EQ(a.count, 1);
    CHECK_EQ(a.free_bytes, 1024 * PAGE);
}

int main(void)
{
    test_init_rejects_bad_areas();
    test_first_fit_and_exhaustion();
    test_free_merges_neighbours();
    test_freed_space_is_reused_first();
    test_bad_frees_change_nothing();
    test_full_array_refuses_a_new_hole();
    test_many_operations_keep_invariants();
    UNIT_TEST_MAIN_END("va_range");
}
