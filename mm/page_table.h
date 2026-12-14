/*
 * mm/page_table.h - Map, unmap and translate in x86_64 4-level page tables.
 *
 * The hardware-independent half of the virtual memory manager: it reads and
 * writes page table memory, but never touches CR3 or the TLB. Callers flush
 * the TLB after changing a live address space (mm/vmm.c does).
 *
 * Page table memory is reached through callbacks, so the same code runs in
 * the kernel (tables allocated by the PMM, accessed through the HHDM) and in
 * host unit tests (tables in an ordinary buffer).
 *
 * Only 4 KiB pages are created. Huge (2 MiB / 1 GiB) pages left by someone
 * else are understood by page_table_translate() and refused by map/unmap.
 */
#ifndef AUREON_MM_PAGE_TABLE_H
#define AUREON_MM_PAGE_TABLE_H

#include <stdbool.h>
#include <stdint.h>

struct page_table_context {
    /* Physical address of the PML4. */
    uint64_t root;
    /* Physical address of a free 4 KiB page for a new table, or 0 if none
     * is left. The page does not need to be zeroed. */
    uint64_t (*alloc_table)(void *opaque);
    /* Where the kernel can read and write physical address `physical`. */
    void *(*physical_to_virtual)(void *opaque, uint64_t physical);
    void *opaque;
};

enum page_table_result {
    PAGE_TABLE_OK = 0,
    PAGE_TABLE_NOT_ALIGNED,    /* an address is not 4 KiB aligned */
    PAGE_TABLE_NOT_CANONICAL,  /* the virtual address is not canonical */
    PAGE_TABLE_NO_MEMORY,      /* alloc_table returned 0 */
    PAGE_TABLE_ALREADY_MAPPED, /* map: the page is already mapped */
    PAGE_TABLE_NOT_MAPPED,     /* unmap: the page is not mapped */
    PAGE_TABLE_HUGE_PAGE,      /* the walk reached a 2 MiB or 1 GiB page */
};

/*
 * Map the 4 KiB page at `virtual_address` to `physical_address`. `flags` are
 * the PTE_* flags of the final entry; PTE_PRESENT is added. Missing tables are
 * allocated and zeroed; tables on the way are made present and writable, and
 * user-accessible if `flags` has PTE_USER, so the final entry alone decides
 * the page's permissions. On PAGE_TABLE_NO_MEMORY, tables already added stay
 * (empty) and nothing is mapped.
 */
enum page_table_result page_table_map(const struct page_table_context *context,
                                      uint64_t virtual_address, uint64_t physical_address,
                                      uint64_t flags);

/* Remove the mapping of the 4 KiB page at `virtual_address`; the physical
 * address it pointed to is stored in `*physical_address` if not NULL. Tables
 * are not freed. */
enum page_table_result page_table_unmap(const struct page_table_context *context,
                                        uint64_t virtual_address, uint64_t *physical_address);

/*
 * Translate `virtual_address` (any byte, including huge pages) to the
 * physical address it maps to. On success, the final entry's flags (without
 * the address bits) go to `*flags` if not NULL. Returns false if unmapped.
 */
bool page_table_translate(const struct page_table_context *context, uint64_t virtual_address,
                          uint64_t *physical_address, uint64_t *flags);

/* Short description of a result, for panic messages. */
const char *page_table_result_name(enum page_table_result result);

#endif /* AUREON_MM_PAGE_TABLE_H */
