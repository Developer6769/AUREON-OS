/*
 * mm/pmm.h - Physical memory manager: allocates 4 KiB physical pages.
 *
 * Built from the bootloader's memory map. Only "usable" regions are handed
 * out. Bootloader-reclaimable memory is not, because the kernel still runs
 * on Limine's page tables and stack and reads its responses from there; it
 * can be released once the kernel has its own (Milestone 0.4).
 *
 * The bitmap itself lives in usable RAM, reached through the higher-half
 * direct map. Safe from any CPU: every change takes pmm_lock with
 * interrupts off.
 */
#ifndef AUREON_MM_PMM_H
#define AUREON_MM_PMM_H

#include <limine.h>
#include <stdbool.h>
#include <stdint.h>

#define PMM_PAGE_SIZE 4096u

/*
 * Returned by pmm_alloc_page() when no memory is left. Physical page 0 is
 * never handed out, so 0 cannot be a valid result.
 */
#define PMM_NO_PAGE 0u

/* Set up the allocator. Panics if the map has no room for the bitmap. */
void pmm_init(const struct limine_memmap_response *map, uint64_t hhdm_offset);

/* Physical address of a free page, now marked used; or PMM_NO_PAGE. The
 * contents are not cleared. */
uint64_t pmm_alloc_page(void);

/*
 * Return a page from pmm_alloc_page(). Panics on an unaligned address, page
 * 0, a page past the end of tracked memory, or a page that is already free.
 * The bitmap does not record why a page is in use, so freeing a page that was
 * reserved rather than allocated (firmware memory, the bitmap itself) is not
 * detected: callers must only free what they allocated.
 */
void pmm_free_page(uint64_t physical_address);

/* `count` physically contiguous pages: the first one's address, or
 * PMM_NO_PAGE. For devices that need contiguous memory. */
uint64_t pmm_alloc_pages(uint64_t count);

/*
 * Free the whole pages of every bootloader-reclaimable region. Call only
 * once nothing uses that memory any more: the kernel runs on its own page
 * tables and stack and has copied what it needs from Limine's responses.
 * The memory map itself lives there, so the ranges are copied first; no
 * Limine response may be read after this returns.
 */
void pmm_reclaim_bootloader_memory(const struct limine_memmap_response *map);

/* Pages the PMM tracks: every page from 0 to the end of the highest usable
 * region, including reserved holes, which stay marked used. */
uint64_t pmm_tracked_page_count(void);

/* Pages currently free. */
uint64_t pmm_free_page_count(void);

/* Whether any byte of [physical_address, +length) is memory the kernel runs
 * in or allocates from (usable, bootloader-reclaimable, the kernel image and
 * modules, the framebuffer), by the boot memory map. Firmware tables, ACPI
 * NVS, reserved ranges and MMIO holes are not. */
bool pmm_is_kernel_ram(uint64_t physical_address, uint64_t length);

/* Kernel virtual address of a physical address, through the HHDM. */
void *pmm_physical_to_virtual(uint64_t physical_address);

#endif /* AUREON_MM_PMM_H */
