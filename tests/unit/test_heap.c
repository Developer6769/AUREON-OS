/*
 * tests/unit/test_heap.c - Host tests for mm/heap.c.
 *
 * Chunks come from aligned_alloc(). heap_check() runs after every
 * operation, and allocations are filled with a pattern that is verified
 * before they are freed, so a block handed out twice or overwritten by the
 * heap's own bookkeeping shows up as a mismatch.
 */
#include "mm/heap.h"
#include "unit_test.h"

#include <stdlib.h>
#include <string.h>

#define MAX_CHUNKS 64

struct test_memory {
    void *chunks[MAX_CHUNKS];
    size_t pages[MAX_CHUNKS];
    int grows;
    int releases;
    int fail_grow; /* grow returns NULL while set */
};

static void *test_grow(size_t pages, void *context)
{
    struct test_memory *memory = context;
    if (memory->fail_grow) {
        return NULL;
    }
    for (int i = 0; i < MAX_CHUNKS; i++) {
        if (memory->chunks[i] == NULL) {
            memory->chunks[i] = aligned_alloc(HEAP_PAGE_SIZE, pages * HEAP_PAGE_SIZE);
            memory->pages[i] = pages;
            memory->grows++;
            /* Garbage, so nothing relies on fresh memory being zero. */
            memset(memory->chunks[i], 0xa5, pages * HEAP_PAGE_SIZE);
            return memory->chunks[i];
        }
    }
    return NULL;
}

static void test_release(void *base, size_t pages, void *context)
{
    struct test_memory *memory = context;
    for (int i = 0; i < MAX_CHUNKS; i++) {
        if (memory->chunks[i] == base) {
            CHECK_EQ(memory->pages[i], pages);
            free(base);
            memory->chunks[i] = NULL;
            memory->releases++;
            return;
        }
    }
    CHECK_EQ(0, 1); /* released something that was never grown */
}

static void release_all(struct test_memory *memory)
{
    for (int i = 0; i < MAX_CHUNKS; i++) {
        free(memory->chunks[i]);
        memory->chunks[i] = NULL;
    }
}

static void setup(struct heap *heap, struct test_memory *memory, size_t min_pages)
{
    memset(memory, 0, sizeof *memory);
    heap_init(heap, test_grow, test_release, memory, min_pages);
}

static void test_basic_allocation(void)
{
    struct heap heap;
    struct test_memory memory;
    setup(&heap, &memory, 4);

    CHECK_EQ(heap_alloc(&heap, 0) == NULL, true);
    CHECK_EQ(memory.grows, 0); /* nothing taken until needed */
    CHECK_EQ(heap_free(&heap, NULL), HEAP_OK);

    unsigned char *a = heap_alloc(&heap, 1);
    unsigned char *b = heap_alloc(&heap, 100);
    unsigned char *c = heap_alloc(&heap, 4000);
    CHECK_EQ(a != NULL && b != NULL && c != NULL, true);
    CHECK_EQ((uintptr_t)a % HEAP_ALIGNMENT, 0);
    CHECK_EQ((uintptr_t)b % HEAP_ALIGNMENT, 0);
    CHECK_EQ((uintptr_t)c % HEAP_ALIGNMENT, 0);
    CHECK_EQ(memory.grows, 1);
    CHECK_EQ(heap.allocation_count, 3);
    /* Blocks follow each other: 48 (minimum), 16 + 112, 16 + 4000. */
    CHECK_EQ((uintptr_t)(b - a), 48);
    CHECK_EQ((uintptr_t)(c - b), 128);
    memset(a, 1, 1);
    memset(b, 2, 100);
    memset(c, 3, 4000);
    CHECK_EQ(heap_check(&heap), true);
    CHECK_EQ(a[0] == 1 && b[99] == 2 && c[3999] == 3, true);

    CHECK_EQ(heap_free(&heap, b), HEAP_OK);
    CHECK_EQ(heap_check(&heap), true);
    /* LIFO free list, first fit: the same size gets the same block back. */
    CHECK_EQ(heap_alloc(&heap, 100) == b, true);
    CHECK_EQ(heap_free(&heap, a), HEAP_OK);
    CHECK_EQ(heap_free(&heap, b), HEAP_OK);
    CHECK_EQ(heap_free(&heap, c), HEAP_OK);
    CHECK_EQ(heap_check(&heap), true);
    CHECK_EQ(heap.used_bytes, 0);
    CHECK_EQ(heap.allocation_count, 0);
    /* Everything merged back into one free block. */
    CHECK_EQ(heap.free_list != NULL, true);
    CHECK_EQ(heap_alloc(&heap, 4 * HEAP_PAGE_SIZE - 48) == a, true);
    CHECK_EQ(memory.grows, 1);
    release_all(&memory);
}

static void test_merging_in_every_order(void)
{
    /* Free three neighbours in all 6 orders: always one free block after. */
    static const int orders[6][3] = {{0, 1, 2}, {0, 2, 1}, {1, 0, 2},
                                     {1, 2, 0}, {2, 0, 1}, {2, 1, 0}};
    for (int o = 0; o < 6; o++) {
        struct heap heap;
        struct test_memory memory;
        setup(&heap, &memory, 1);
        void *blocks[3];
        for (int i = 0; i < 3; i++) {
            blocks[i] = heap_alloc(&heap, 200);
        }
        for (int i = 0; i < 3; i++) {
            CHECK_EQ(heap_free(&heap, blocks[orders[o][i]]), HEAP_OK);
            CHECK_EQ(heap_check(&heap), true);
        }
        /* The whole chunk is one block again: the largest request fits. */
        CHECK_EQ(heap_alloc(&heap, HEAP_PAGE_SIZE - 48) == blocks[0], true);
        CHECK_EQ(memory.grows, 1);
        release_all(&memory);
    }
}

static void test_bad_frees_change_nothing(void)
{
    struct heap heap;
    struct test_memory memory;
    setup(&heap, &memory, 1);
    unsigned char *a = heap_alloc(&heap, 64);
    unsigned char *b = heap_alloc(&heap, 64);
    unsigned char *c = heap_alloc(&heap, 64);
    memset(a, 0, 64);
    int outside = 0;

    CHECK_EQ(heap_free(&heap, a + 1), HEAP_NOT_A_HEAP_POINTER);
    CHECK_EQ(heap_free(&heap, &outside), HEAP_NOT_A_HEAP_POINTER);
    CHECK_EQ(heap_free(&heap, a + 32), HEAP_CORRUPT_HEADER); /* inside a, zeroed */
    CHECK_EQ(heap_check(&heap), true);

    CHECK_EQ(heap_free(&heap, b), HEAP_OK);
    CHECK_EQ(heap_free(&heap, b), HEAP_DOUBLE_FREE);
    /* a merges with the free b: b's header is now inside a free block, and
     * freeing it again is still reported as a double free. */
    CHECK_EQ(heap_free(&heap, a), HEAP_OK);
    CHECK_EQ(heap_free(&heap, b), HEAP_DOUBLE_FREE);
    CHECK_EQ(heap_free(&heap, a), HEAP_DOUBLE_FREE);
    CHECK_EQ(heap_check(&heap), true);

    /* An overflow into the header of a used block, as a buffer overrun from
     * the block before it would do, makes freeing it fail. */
    c[-16] ^= 0x40;
    CHECK_EQ(heap_free(&heap, c), HEAP_CORRUPT_HEADER);
    CHECK_EQ(heap_check(&heap), false);
    c[-16] ^= 0x40;
    CHECK_EQ(heap_check(&heap), true);
    CHECK_EQ(heap_free(&heap, c), HEAP_OK);
    CHECK_EQ(heap_check(&heap), true);

    /* The other order: y is merged into the free x before it, so y's header
     * is left inside a free block, and must not still say "used". */
    void *x = heap_alloc(&heap, 64);
    void *y = heap_alloc(&heap, 64);
    void *z = heap_alloc(&heap, 64);
    CHECK_EQ(heap_free(&heap, x), HEAP_OK);
    CHECK_EQ(heap_free(&heap, y), HEAP_OK);
    CHECK_EQ(heap_free(&heap, y), HEAP_DOUBLE_FREE);
    CHECK_EQ(heap_check(&heap), true);
    CHECK_EQ(heap_free(&heap, z), HEAP_OK);
    release_all(&memory);
}

static void test_growth_and_release(void)
{
    struct heap heap;
    struct test_memory memory;
    setup(&heap, &memory, 2);

    void *small = heap_alloc(&heap, 32);
    CHECK_EQ(memory.grows, 1);
    CHECK_EQ(heap.chunk_bytes, 2 * HEAP_PAGE_SIZE);
    /* Too large for the minimum chunk: a chunk sized to fit. */
    unsigned char *large = heap_alloc(&heap, 5 * HEAP_PAGE_SIZE);
    CHECK_EQ(large != NULL, true);
    CHECK_EQ(memory.grows, 2);
    CHECK_EQ(heap.chunk_count, 2);
    CHECK_EQ(heap.chunk_bytes, 2 * HEAP_PAGE_SIZE + 6 * HEAP_PAGE_SIZE);
    memset(large, 7, 5 * HEAP_PAGE_SIZE);
    CHECK_EQ(heap_check(&heap), true);

    /* Its chunk becomes entirely free and goes back. */
    CHECK_EQ(heap_free(&heap, large), HEAP_OK);
    CHECK_EQ(memory.releases, 1);
    CHECK_EQ(heap.chunk_count, 1);
    CHECK_EQ(heap_check(&heap), true);
    /* The last chunk is kept, so freeing everything does not thrash. */
    CHECK_EQ(heap_free(&heap, small), HEAP_OK);
    CHECK_EQ(memory.releases, 1);
    CHECK_EQ(heap.chunk_count, 1);

    /* Growth failure: NULL, and the heap is unchanged. */
    memory.fail_grow = 1;
    CHECK_EQ(heap_alloc(&heap, 100 * HEAP_PAGE_SIZE) == NULL, true);
    CHECK_EQ(heap.chunk_count, 1);
    CHECK_EQ(heap_check(&heap), true);
    /* What fits in the existing chunk still works. */
    CHECK_EQ(heap_alloc(&heap, 1000) != NULL, true);
    /* Sizes so large they would overflow are refused without growing. */
    memory.fail_grow = 0;
    CHECK_EQ(heap_alloc(&heap, SIZE_MAX) == NULL, true);
    CHECK_EQ(heap_alloc(&heap, SIZE_MAX / 2 + 1) == NULL, true);
    CHECK_EQ(memory.grows, 2);
    CHECK_EQ(heap_check(&heap), true);
    release_all(&memory);
}

static void test_freed_memory_is_overwritten(void)
{
    struct heap heap;
    struct test_memory memory;
    setup(&heap, &memory, 1);
    unsigned char *a = heap_alloc(&heap, 200);
    unsigned char *b = heap_alloc(&heap, 200);
    unsigned char *c = heap_alloc(&heap, 200);
    memset(a, 1, 200);
    memset(b, 2, 200);
    memset(c, 3, 200);
    CHECK_EQ(heap_free(&heap, b), HEAP_OK); /* alone, then merged with it */
    CHECK_EQ(heap_free(&heap, a), HEAP_OK);
    size_t left = 0;
    for (size_t i = 16; i < 200; i++) { /* the first 16 bytes are list links */
        left += (a[i] != 0xdf) + (b[i] != 0xdf);
    }
    CHECK_EQ(left, 0);
    CHECK_EQ(c[0] == 3 && c[199] == 3, true);
    CHECK_EQ(heap_check(&heap), true);
    release_all(&memory);
}

static void test_random_operations(void)
{
    /* A deterministic random mix of sizes, with up to 128 live blocks. */
    enum { SLOTS = 128, STEPS = 20000 };
    struct heap heap;
    struct test_memory memory;
    unsigned char *pointers[SLOTS] = {0};
    size_t sizes[SLOTS] = {0};
    uint64_t state = 0x1234567887654321ull;
    int failures = 0;

    setup(&heap, &memory, 4);
    for (int step = 0; step < STEPS; step++) {
        state = state * 6364136223846793005ull + 1442695040888963407ull;
        const unsigned slot = (unsigned)(state >> 33) % SLOTS;
        if (pointers[slot] == NULL) {
            const uint64_t kind = (state >> 20) % 16;
            size_t size = kind == 0  ? 8192 + (size_t)(state >> 40) % 30000
                          : kind < 4 ? 1 + (size_t)(state >> 40) % 2048
                                     : 1 + (size_t)(state >> 40) % 128;
            pointers[slot] = heap_alloc(&heap, size);
            sizes[slot] = size;
            if (pointers[slot] == NULL || (uintptr_t)pointers[slot] % HEAP_ALIGNMENT != 0) {
                failures++;
                continue;
            }
            memset(pointers[slot], (int)(slot + 1), size);
        } else {
            for (size_t i = 0; i < sizes[slot]; i++) {
                if (pointers[slot][i] != (unsigned char)(slot + 1)) {
                    failures++;
                    break;
                }
            }
            if (heap_free(&heap, pointers[slot]) != HEAP_OK) {
                failures++;
            }
            pointers[slot] = NULL;
        }
        if (!heap_check(&heap)) {
            failures++;
        }
    }
    CHECK_EQ(failures, 0);
    for (unsigned slot = 0; slot < SLOTS; slot++) {
        CHECK_EQ(heap_free(&heap, pointers[slot]), HEAP_OK);
    }
    CHECK_EQ(heap_check(&heap), true);
    CHECK_EQ(heap.used_bytes, 0);
    CHECK_EQ(heap.allocation_count, 0);
    CHECK_EQ(heap.chunk_count, 1);
    CHECK_EQ(memory.grows - memory.releases, 1);
    release_all(&memory);
}

int main(void)
{
    test_basic_allocation();
    test_merging_in_every_order();
    test_bad_frees_change_nothing();
    test_growth_and_release();
    test_freed_memory_is_overwritten();
    test_random_operations();
    CHECK_EQ(heap_result_name(HEAP_DOUBLE_FREE)[0] != '\0', true);
    UNIT_TEST_MAIN_END("heap");
}
