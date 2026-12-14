/*
 * mm/page_table.c - Map, unmap and translate in 4-level page tables.
 * See page_table.h.
 */
#include "mm/page_table.h"

#include "arch/x86_64/paging.h"

#include <stddef.h>

#define TOP_LEVEL 4u

/* Offset mask of a page mapped by an entry at `level` (1 = 4 KiB, 2 = 2 MiB,
 * 3 = 1 GiB). */
static uint64_t page_offset_mask(unsigned int level)
{
    return (1ull << (12u + 9u * (level - 1u))) - 1u;
}

static uint64_t *table_at(const struct page_table_context *context, uint64_t physical)
{
    return context->physical_to_virtual(context->opaque, physical);
}

static enum page_table_result check_virtual(uint64_t virtual_address)
{
    if (!paging_is_canonical(virtual_address)) {
        return PAGE_TABLE_NOT_CANONICAL;
    }
    if (virtual_address % PAGING_PAGE_SIZE != 0) {
        return PAGE_TABLE_NOT_ALIGNED;
    }
    return PAGE_TABLE_OK;
}

/*
 * Walk to the page table (level 1) covering `virtual_address`. With
 * `create`, missing tables are allocated, zeroed and linked with
 * `table_flags`. On success, `*entry` points at the level-1 entry.
 */
static enum page_table_result walk(const struct page_table_context *context,
                                   uint64_t virtual_address, bool create, uint64_t table_flags,
                                   uint64_t **entry)
{
    uint64_t *table = table_at(context, context->root);

    for (unsigned int level = TOP_LEVEL; level > 1; level--) {
        uint64_t *slot = &table[paging_index(virtual_address, level)];

        if (!paging_entry_present(*slot)) {
            if (!create) {
                return PAGE_TABLE_NOT_MAPPED;
            }
            const uint64_t new_table = context->alloc_table(context->opaque);
            if (new_table == 0) {
                return PAGE_TABLE_NO_MEMORY;
            }
            uint64_t *contents = table_at(context, new_table);
            for (unsigned int i = 0; i < PAGING_ENTRIES_PER_TABLE; i++) {
                contents[i] = 0;
            }
            *slot = paging_make_entry(new_table, table_flags | PTE_PRESENT);
        } else if (*slot & PTE_HUGE) {
            return PAGE_TABLE_HUGE_PAGE;
        } else if (create) {
            /* An existing table may have been created for a kernel-only
             * mapping; a user mapping below it needs the bit too. */
            *slot |= table_flags & PTE_USER;
        }
        table = table_at(context, paging_entry_address(*slot));
    }

    *entry = &table[paging_index(virtual_address, 1)];
    return PAGE_TABLE_OK;
}

enum page_table_result page_table_map(const struct page_table_context *context,
                                      uint64_t virtual_address, uint64_t physical_address,
                                      uint64_t flags)
{
    enum page_table_result result = check_virtual(virtual_address);
    if (result != PAGE_TABLE_OK) {
        return result;
    }
    if (physical_address % PAGING_PAGE_SIZE != 0 || (physical_address & ~PTE_ADDRESS_MASK) != 0) {
        return PAGE_TABLE_NOT_ALIGNED;
    }

    /* Tables on the way never restrict: writes and execution are decided
     * by the final entry. */
    const uint64_t table_flags = PTE_WRITABLE | (flags & PTE_USER);
    uint64_t *entry;
    result = walk(context, virtual_address, true, table_flags, &entry);
    if (result != PAGE_TABLE_OK) {
        return result;
    }
    if (paging_entry_present(*entry)) {
        return PAGE_TABLE_ALREADY_MAPPED;
    }
    *entry = paging_make_entry(physical_address, (flags & ~PTE_ADDRESS_MASK) | PTE_PRESENT);
    return PAGE_TABLE_OK;
}

enum page_table_result page_table_unmap(const struct page_table_context *context,
                                        uint64_t virtual_address, uint64_t *physical_address)
{
    enum page_table_result result = check_virtual(virtual_address);
    if (result != PAGE_TABLE_OK) {
        return result;
    }

    uint64_t *entry;
    result = walk(context, virtual_address, false, 0, &entry);
    if (result != PAGE_TABLE_OK) {
        return result;
    }
    if (!paging_entry_present(*entry)) {
        return PAGE_TABLE_NOT_MAPPED;
    }
    if (physical_address != NULL) {
        *physical_address = paging_entry_address(*entry);
    }
    *entry = 0;
    return PAGE_TABLE_OK;
}

bool page_table_translate(const struct page_table_context *context, uint64_t virtual_address,
                          uint64_t *physical_address, uint64_t *flags)
{
    if (!paging_is_canonical(virtual_address)) {
        return false;
    }

    const uint64_t *table = table_at(context, context->root);
    for (unsigned int level = TOP_LEVEL; level >= 1; level--) {
        const uint64_t entry = table[paging_index(virtual_address, level)];
        if (!paging_entry_present(entry)) {
            return false;
        }
        /* A huge page ends the walk at level 3 or 2; level 1 always does. */
        if (level == 1 || (level <= 3 && (entry & PTE_HUGE))) {
            const uint64_t mask = page_offset_mask(level);
            if (physical_address != NULL) {
                *physical_address =
                    (paging_entry_address(entry) & ~mask) | (virtual_address & mask);
            }
            if (flags != NULL) {
                *flags = entry & ~PTE_ADDRESS_MASK;
            }
            return true;
        }
        table = table_at(context, paging_entry_address(entry));
    }
    return false;
}

const char *page_table_result_name(enum page_table_result result)
{
    switch (result) {
    case PAGE_TABLE_OK:
        return "ok";
    case PAGE_TABLE_NOT_ALIGNED:
        return "address not page-aligned";
    case PAGE_TABLE_NOT_CANONICAL:
        return "virtual address not canonical";
    case PAGE_TABLE_NO_MEMORY:
        return "out of memory for page tables";
    case PAGE_TABLE_ALREADY_MAPPED:
        return "page already mapped";
    case PAGE_TABLE_NOT_MAPPED:
        return "page not mapped";
    case PAGE_TABLE_HUGE_PAGE:
        return "address is inside a huge page";
    }
    return "unknown result";
}
