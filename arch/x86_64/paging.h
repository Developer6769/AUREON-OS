/*
 * arch/x86_64/paging.h - x86_64 4-level page table entries and indexes.
 *
 * A virtual address is translated through four tables of 512 eight-byte
 * entries each: PML4 -> PDPT -> page directory -> page table -> 4 KiB page.
 * Bits 47-39 of the address index the PML4, 38-30 the PDPT, 29-21 the page
 * directory, 20-12 the page table; bits 11-0 are the offset in the page.
 * Bits 63-48 must copy bit 47 ("canonical" addresses).
 *
 * Every entry holds the physical address of the next table (or of the page)
 * in bits 51-12, and flags in the rest (Intel SDM Vol. 3A, section 5.5).
 *
 * Pure definitions and inline functions, also used by host unit tests.
 */
#ifndef AUREON_ARCH_X86_64_PAGING_H
#define AUREON_ARCH_X86_64_PAGING_H

#include <stdbool.h>
#include <stdint.h>

#define PAGING_PAGE_SIZE         4096u
#define PAGING_ENTRIES_PER_TABLE 512u

/* Entry flags. */
#define PTE_PRESENT       (1ull << 0) /* the entry is valid */
#define PTE_WRITABLE      (1ull << 1) /* writes allowed (else read-only) */
#define PTE_USER          (1ull << 2) /* ring 3 may access (else kernel only) */
#define PTE_WRITE_THROUGH (1ull << 3)
#define PTE_CACHE_DISABLE (1ull << 4)
#define PTE_ACCESSED      (1ull << 5)  /* set by the CPU on any access */
#define PTE_DIRTY         (1ull << 6)  /* set by the CPU on a write (pages only) */
#define PTE_HUGE          (1ull << 7)  /* in a PDPT/PD entry: 1 GiB / 2 MiB page */
#define PTE_GLOBAL        (1ull << 8)  /* kept in the TLB across CR3 switches */
#define PTE_SHARED        (1ull << 9)  /* the CPU ignores it: not freed with the address space */
#define PTE_NO_EXECUTE    (1ull << 63) /* instruction fetches fault (needs EFER.NXE) */

/* Bits 51-12: the physical address of the next table or of the page. */
#define PTE_ADDRESS_MASK 0x000ffffffffff000ull

/* Index into the table at `level` (4 = PML4 ... 1 = page table). */
static inline unsigned int paging_index(uint64_t virtual_address, unsigned int level)
{
    return (unsigned int)(virtual_address >> (12u + 9u * (level - 1u))) & 0x1ffu;
}

/* An entry pointing at `physical_address` (low 12 bits and bits above 51
 * are dropped) with `flags`. */
static inline uint64_t paging_make_entry(uint64_t physical_address, uint64_t flags)
{
    return (physical_address & PTE_ADDRESS_MASK) | flags;
}

static inline uint64_t paging_entry_address(uint64_t entry)
{
    return entry & PTE_ADDRESS_MASK;
}

static inline bool paging_entry_present(uint64_t entry)
{
    return (entry & PTE_PRESENT) != 0;
}

/* True if bits 63-48 all equal bit 47. */
static inline bool paging_is_canonical(uint64_t virtual_address)
{
    const uint64_t upper = virtual_address >> 47;
    return upper == 0 || upper == 0x1ffff;
}

#endif /* AUREON_ARCH_X86_64_PAGING_H */
