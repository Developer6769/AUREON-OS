/*
 * mm/vmm.h - Virtual memory manager: the kernel's own page tables.
 *
 * vmm_init() replaces the page tables Limine built with the kernel's own:
 *
 *   - the kernel image, each part with its own permissions (W^X): text
 *     read+execute, rodata read-only, data and Limine requests read+write
 *     and no-execute;
 *   - the higher-half direct map (HHDM) at the same offset Limine used, for
 *     the same memory types except the framebuffer, all no-execute; the
 *     kernel image's own HHDM alias is read-only.
 *
 * Nothing in the lower half is mapped. Afterwards the Limine page tables are
 * no longer used, though their memory is not freed yet.
 */
#ifndef AUREON_MM_VMM_H
#define AUREON_MM_VMM_H

#include "mm/page_table.h"

#include <limine.h>
#include <stdbool.h>
#include <stdint.h>

/*
 * Build the kernel page tables and switch to them. `kernel_physical_base` and
 * `kernel_virtual_base` come from Limine's executable address response. Needs
 * the PMM (pmm_init) for table memory. Panics on any failure.
 */
void vmm_init(const struct limine_memmap_response *map, uint64_t kernel_physical_base,
              uint64_t kernel_virtual_base);

/*
 * Map / unmap one 4 KiB page in the kernel address space, flushing the TLB
 * entry. PTE_NO_EXECUTE is dropped if the CPU does not support it.
 */
enum page_table_result vmm_map_page(uint64_t virtual_address, uint64_t physical_address,
                                    uint64_t flags);
enum page_table_result vmm_unmap_page(uint64_t virtual_address, uint64_t *physical_address);

/* Translate in the kernel address space; see page_table_translate(). */
bool vmm_translate(uint64_t virtual_address, uint64_t *physical_address, uint64_t *flags);

/*
 * The boot CPU's kernel stack: BOOT_STACK_PAGES pages ending at
 * VMM_BOOT_STACK_TOP, with one unmapped guard page directly below, so an
 * overflow faults instead of silently overwriting whatever lies beneath.
 */
#define VMM_BOOT_STACK_GUARD  0xffffe00000000000ull
#define VMM_BOOT_STACK_PAGES  16u /* 64 KiB, as much as Limine's stack */
#define VMM_BOOT_STACK_BOTTOM (VMM_BOOT_STACK_GUARD + 0x1000ull)
#define VMM_BOOT_STACK_TOP    (VMM_BOOT_STACK_BOTTOM + VMM_BOOT_STACK_PAGES * 0x1000ull)

/* Map the boot stack (zeroed pages from the PMM) and return its top. Panics
 * if memory runs out. Call once. */
uint64_t vmm_map_boot_stack(void);

/* Physical address of the kernel PML4 (the value loaded into CR3). */
uint64_t vmm_kernel_root(void);

/*
 * Check the live address space once, after vmm_init(): CR3 holds the kernel
 * root; text, rodata and data have their intended permissions; and a page
 * mapped at an unused address can be written there, read back through the
 * HHDM, and unmapped again. Panics on any failure.
 */
void vmm_self_test(void);

#endif /* AUREON_MM_VMM_H */
