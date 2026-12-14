/*
 * tests/unit/test_page_table.c - Host tests for mm/page_table.c.
 *
 * Physical memory is simulated by an arena of pages that pretends to start
 * at physical address 0x40000000: if the code ever used a physical address
 * as a pointer, or a pointer as a physical address, the walk would go
 * outside the arena and AddressSanitizer would stop the test.
 */
#include "arch/x86_64/paging.h"
#include "mm/page_table.h"
#include "unit_test.h"

#include <stdlib.h>
#include <string.h>

#define ARENA_BASE  0x40000000ull
#define ARENA_PAGES 32u

struct arena {
    unsigned char *memory;
    unsigned int used;  /* pages handed out (the root is page 0) */
    unsigned int limit; /* alloc_table fails at this many pages */
};

static uint64_t arena_alloc(void *opaque)
{
    struct arena *arena = opaque;
    if (arena->used >= arena->limit) {
        return 0;
    }
    /* Dirty the page: the mapper must zero new tables itself. */
    memset(arena->memory + (size_t)arena->used * PAGING_PAGE_SIZE, 0xa5, PAGING_PAGE_SIZE);
    return ARENA_BASE + (uint64_t)arena->used++ * PAGING_PAGE_SIZE;
}

static void *arena_to_virtual(void *opaque, uint64_t physical)
{
    struct arena *arena = opaque;
    if (physical < ARENA_BASE || physical >= ARENA_BASE + ARENA_PAGES * PAGING_PAGE_SIZE) {
        fprintf(stderr, "physical address 0x%llx outside the arena\n",
                (unsigned long long)physical);
        abort();
    }
    return arena->memory + (physical - ARENA_BASE);
}

/* A fresh address space: an arena with a zeroed root table in page 0. */
static struct page_table_context make_space(struct arena *arena, unsigned int limit)
{
    arena->memory = aligned_alloc(PAGING_PAGE_SIZE, ARENA_PAGES * PAGING_PAGE_SIZE);
    if (arena->memory == NULL) {
        abort();
    }
    memset(arena->memory, 0, PAGING_PAGE_SIZE);
    arena->used = 1;
    arena->limit = limit;
    return (struct page_table_context){
        .root = ARENA_BASE,
        .alloc_table = arena_alloc,
        .physical_to_virtual = arena_to_virtual,
        .opaque = arena,
    };
}

static void test_map_and_translate(void)
{
    struct arena arena;
    const struct page_table_context space = make_space(&arena, ARENA_PAGES);
    const uint64_t va = 0xffffffff80123000ull;
    uint64_t pa = 0;
    uint64_t flags = 0;

    CHECK_EQ(page_table_translate(&space, va, &pa, &flags), false);
    CHECK_EQ(page_table_map(&space, va, 0x7654000, PTE_WRITABLE | PTE_NO_EXECUTE), PAGE_TABLE_OK);
    /* PDPT, page directory and page table were added: 3 pages plus the root. */
    CHECK_EQ(arena.used, 4);

    CHECK_EQ(page_table_translate(&space, va + 0x9ab, &pa, &flags), true);
    CHECK_EQ(pa, 0x76549ab);
    CHECK_EQ(flags, PTE_PRESENT | PTE_WRITABLE | PTE_NO_EXECUTE);
    /* The neighbouring pages are not mapped. */
    CHECK_EQ(page_table_translate(&space, va + PAGING_PAGE_SIZE, NULL, NULL), false);
    CHECK_EQ(page_table_translate(&space, va - 1, NULL, NULL), false);

    /* Intermediate entries are present + writable and never no-execute. */
    const uint64_t *root = arena_to_virtual(&arena, ARENA_BASE);
    CHECK_EQ(root[511] & ~PTE_ADDRESS_MASK, PTE_PRESENT | PTE_WRITABLE);
    free(arena.memory);
}

static void test_tables_are_shared(void)
{
    struct arena arena;
    const struct page_table_context space = make_space(&arena, ARENA_PAGES);

    /* 512 pages under one page table need no new tables after the first. */
    for (uint64_t i = 0; i < PAGING_ENTRIES_PER_TABLE; i++) {
        CHECK_EQ(page_table_map(&space, 0x200000 + i * PAGING_PAGE_SIZE, 0x1000000 + i * 0x1000,
                                PTE_WRITABLE),
                 PAGE_TABLE_OK);
    }
    CHECK_EQ(arena.used, 4);
    /* The next 2 MiB needs one more page table, nothing else. */
    CHECK_EQ(page_table_map(&space, 0x400000, 0x5000, 0), PAGE_TABLE_OK);
    CHECK_EQ(arena.used, 5);

    uint64_t pa = 0;
    CHECK_EQ(page_table_translate(&space, 0x200000 + 511 * 0x1000 + 0x10, &pa, NULL), true);
    CHECK_EQ(pa, 0x1000000 + 511 * 0x1000 + 0x10);
    free(arena.memory);
}

static void test_rejected_arguments(void)
{
    struct arena arena;
    const struct page_table_context space = make_space(&arena, ARENA_PAGES);

    CHECK_EQ(page_table_map(&space, 0x1001, 0x2000, 0), PAGE_TABLE_NOT_ALIGNED);
    CHECK_EQ(page_table_map(&space, 0x1000, 0x2001, 0), PAGE_TABLE_NOT_ALIGNED);
    /* A physical address beyond 52 bits cannot be encoded. */
    CHECK_EQ(page_table_map(&space, 0x1000, 1ull << 52, 0), PAGE_TABLE_NOT_ALIGNED);
    CHECK_EQ(page_table_map(&space, 0x0000800000000000ull, 0x2000, 0), PAGE_TABLE_NOT_CANONICAL);
    CHECK_EQ(page_table_translate(&space, 0x0000800000000000ull, NULL, NULL), false);
    /* Nothing was allocated for rejected calls. */
    CHECK_EQ(arena.used, 1);

    CHECK_EQ(page_table_map(&space, 0x1000, 0x2000, 0), PAGE_TABLE_OK);
    CHECK_EQ(page_table_map(&space, 0x1000, 0x3000, 0), PAGE_TABLE_ALREADY_MAPPED);
    uint64_t pa = 0;
    CHECK_EQ(page_table_translate(&space, 0x1000, &pa, NULL), true);
    CHECK_EQ(pa, 0x2000); /* the first mapping is untouched */
    free(arena.memory);
}

static void test_unmap(void)
{
    struct arena arena;
    const struct page_table_context space = make_space(&arena, ARENA_PAGES);
    uint64_t pa = 0;

    CHECK_EQ(page_table_unmap(&space, 0x5000, &pa), PAGE_TABLE_NOT_MAPPED);
    CHECK_EQ(arena.used, 1); /* unmap never allocates */

    CHECK_EQ(page_table_map(&space, 0x5000, 0x9000, PTE_WRITABLE), PAGE_TABLE_OK);
    CHECK_EQ(page_table_map(&space, 0x6000, 0xa000, PTE_WRITABLE), PAGE_TABLE_OK);
    CHECK_EQ(page_table_unmap(&space, 0x5000, &pa), PAGE_TABLE_OK);
    CHECK_EQ(pa, 0x9000);
    CHECK_EQ(page_table_translate(&space, 0x5000, NULL, NULL), false);
    CHECK_EQ(page_table_translate(&space, 0x6000, NULL, NULL), true);
    CHECK_EQ(page_table_unmap(&space, 0x5000, NULL), PAGE_TABLE_NOT_MAPPED);
    CHECK_EQ(page_table_unmap(&space, 0x5001, NULL), PAGE_TABLE_NOT_ALIGNED);
    /* The page can be mapped again. */
    CHECK_EQ(page_table_map(&space, 0x5000, 0xb000, 0), PAGE_TABLE_OK);
    free(arena.memory);
}

static void test_out_of_memory(void)
{
    struct arena arena;
    /* Room for the root and two tables: the walk fails at the page table. */
    const struct page_table_context space = make_space(&arena, 3);

    CHECK_EQ(page_table_map(&space, 0x1000, 0x2000, 0), PAGE_TABLE_NO_MEMORY);
    CHECK_EQ(page_table_translate(&space, 0x1000, NULL, NULL), false);
    /* With more memory, the half-built path is reused and completed. */
    arena.limit = 4;
    CHECK_EQ(page_table_map(&space, 0x1000, 0x2000, 0), PAGE_TABLE_OK);
    CHECK_EQ(arena.used, 4);
    free(arena.memory);
}

static void test_user_mappings(void)
{
    struct arena arena;
    const struct page_table_context space = make_space(&arena, ARENA_PAGES);

    /* A kernel mapping first, then a user mapping under the same tables:
     * the shared tables must become user-accessible. */
    CHECK_EQ(page_table_map(&space, 0x400000, 0x1000, PTE_WRITABLE), PAGE_TABLE_OK);
    const uint64_t *root = arena_to_virtual(&arena, ARENA_BASE);
    CHECK_EQ(root[0] & PTE_USER, 0);
    CHECK_EQ(page_table_map(&space, 0x401000, 0x2000, PTE_USER), PAGE_TABLE_OK);
    CHECK_EQ(root[0] & PTE_USER, PTE_USER);
    uint64_t flags = 0;
    CHECK_EQ(page_table_translate(&space, 0x400000, NULL, &flags), true);
    CHECK_EQ(flags & PTE_USER, 0); /* the kernel page itself stays kernel-only */
    free(arena.memory);
}

static void test_huge_pages(void)
{
    struct arena arena;
    const struct page_table_context space = make_space(&arena, ARENA_PAGES);

    /* Build PML4[0] -> PDPT with a 1 GiB page at PDPT[1] and a page
     * directory at PDPT[0] holding a 2 MiB page at PD[3], by hand. */
    uint64_t *root = arena_to_virtual(&arena, ARENA_BASE);
    const uint64_t pdpt_pa = arena_alloc(&arena);
    const uint64_t pd_pa = arena_alloc(&arena);
    uint64_t *pdpt = arena_to_virtual(&arena, pdpt_pa);
    uint64_t *pd = arena_to_virtual(&arena, pd_pa);
    memset(pdpt, 0, PAGING_PAGE_SIZE);
    memset(pd, 0, PAGING_PAGE_SIZE);
    root[0] = paging_make_entry(pdpt_pa, PTE_PRESENT | PTE_WRITABLE);
    pdpt[0] = paging_make_entry(pd_pa, PTE_PRESENT | PTE_WRITABLE);
    pdpt[1] = paging_make_entry(0x80000000ull, PTE_PRESENT | PTE_HUGE);
    /* Bit 12 of a huge entry is the PAT bit, not address: it must be ignored. */
    pd[3] = paging_make_entry(0x00e00000ull, PTE_PRESENT | PTE_HUGE | PTE_WRITABLE) | (1ull << 12);

    uint64_t pa = 0;
    uint64_t flags = 0;
    CHECK_EQ(page_table_translate(&space, 0x40000000ull + 0x12345678, &pa, NULL), true);
    CHECK_EQ(pa, 0x80000000ull + 0x12345678);
    CHECK_EQ(page_table_translate(&space, 0x600000ull + 0x1abcd, &pa, &flags), true);
    CHECK_EQ(pa, 0x00e00000ull + 0x1abcd);
    CHECK_EQ(flags & PTE_HUGE, PTE_HUGE);

    /* Mapping or unmapping a 4 KiB page inside a huge page is refused. */
    CHECK_EQ(page_table_map(&space, 0x601000, 0x1000, 0), PAGE_TABLE_HUGE_PAGE);
    CHECK_EQ(page_table_unmap(&space, 0x40001000ull, NULL), PAGE_TABLE_HUGE_PAGE);
    free(arena.memory);
}

static void test_result_names(void)
{
    CHECK_EQ(strcmp(page_table_result_name(PAGE_TABLE_OK), "ok"), 0);
    CHECK_EQ(strcmp(page_table_result_name(PAGE_TABLE_NO_MEMORY), "out of memory for page tables"),
             0);
    CHECK_EQ(strcmp(page_table_result_name((enum page_table_result)99), "unknown result"), 0);
}

int main(void)
{
    test_map_and_translate();
    test_tables_are_shared();
    test_rejected_arguments();
    test_unmap();
    test_out_of_memory();
    test_user_mappings();
    test_huge_pages();
    test_result_names();
    UNIT_TEST_MAIN_END("page_table");
}
