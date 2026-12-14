/*
 * tests/unit/test_paging.c - Host tests for arch/x86_64/paging.h.
 *
 * Expected values are worked out by hand from the address and entry layout
 * in Intel SDM Vol. 3A, section 5.5.
 */
#include "arch/x86_64/paging.h"
#include "unit_test.h"

static void test_indexes(void)
{
    /* The kernel base 0xffffffff80000000: PML4 511, PDPT 510, PD 0, PT 0. */
    CHECK_EQ(paging_index(0xffffffff80000000ull, 4), 511);
    CHECK_EQ(paging_index(0xffffffff80000000ull, 3), 510);
    CHECK_EQ(paging_index(0xffffffff80000000ull, 2), 0);
    CHECK_EQ(paging_index(0xffffffff80000000ull, 1), 0);
    /* The HHDM base 0xffff800000000000: PML4 256, everything else 0. */
    CHECK_EQ(paging_index(0xffff800000000000ull, 4), 256);
    CHECK_EQ(paging_index(0xffff800000000000ull, 3), 0);
    /* One distinct index per level: 1 << 39 | 2 << 30 | 3 << 21 | 4 << 12 | 0x567. */
    const uint64_t address = (1ull << 39) | (2ull << 30) | (3ull << 21) | (4ull << 12) | 0x567;
    CHECK_EQ(paging_index(address, 4), 1);
    CHECK_EQ(paging_index(address, 3), 2);
    CHECK_EQ(paging_index(address, 2), 3);
    CHECK_EQ(paging_index(address, 1), 4);
    /* The offset bits never leak into the page table index. */
    CHECK_EQ(paging_index(0xfff, 1), 0);
    CHECK_EQ(paging_index(0x1000, 1), 1);
}

static void test_entries(void)
{
    const uint64_t entry =
        paging_make_entry(0x12345000, PTE_PRESENT | PTE_WRITABLE | PTE_NO_EXECUTE);
    CHECK_EQ(entry, 0x8000000012345003ull);
    CHECK_EQ(paging_entry_address(entry), 0x12345000);
    CHECK_EQ(paging_entry_present(entry), true);
    CHECK_EQ(paging_entry_present(paging_make_entry(0x12345000, PTE_WRITABLE)), false);

    /* Offset bits and bits above 51 in the address are dropped, so they can
     * never turn into flags. */
    CHECK_EQ(paging_make_entry(0x12345fff, 0), 0x12345000);
    CHECK_EQ(paging_make_entry(0xfff0000000001000ull, 0), 0x0000000000001000);
    /* The largest physical address the format can hold (52 bits). */
    CHECK_EQ(paging_entry_address(UINT64_MAX), 0x000ffffffffff000ull);
}

static void test_canonical(void)
{
    CHECK_EQ(paging_is_canonical(0), true);
    CHECK_EQ(paging_is_canonical(0x00007fffffffffffull), true);
    CHECK_EQ(paging_is_canonical(0x0000800000000000ull), false);
    CHECK_EQ(paging_is_canonical(0xffff7fffffffffffull), false);
    CHECK_EQ(paging_is_canonical(0xffff800000000000ull), true);
    CHECK_EQ(paging_is_canonical(UINT64_MAX), true);
}

int main(void)
{
    test_indexes();
    test_entries();
    test_canonical();
    UNIT_TEST_MAIN_END("paging");
}
