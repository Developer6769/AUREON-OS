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
 * Kernel stacks live in a dedicated area, one fixed 128 KiB slot each. A slot
 * starts with an unmapped guard page and the stack follows directly above
 * it, so an overflow faults instead of silently overwriting whatever lies
 * beneath. The rest of the slot stays unmapped too.
 */
#define VMM_STACK_AREA      0xffffe00000000000ull
#define VMM_STACK_SLOT_SIZE 0x20000ull
#define VMM_STACK_MAX_PAGES 31u /* a slot minus its guard page */

/* Lowest stack address (just above the guard page) of slot `slot`. */
#define VMM_STACK_BOTTOM(slot) (VMM_STACK_AREA + (uint64_t)(slot) * VMM_STACK_SLOT_SIZE + 0x1000ull)

/* The boot CPU's kernel stack is slot 0: 64 KiB, as much as Limine's. */
#define VMM_BOOT_STACK_SLOT   0u
#define VMM_BOOT_STACK_PAGES  16u
#define VMM_BOOT_STACK_GUARD  VMM_STACK_AREA
#define VMM_BOOT_STACK_BOTTOM VMM_STACK_BOTTOM(VMM_BOOT_STACK_SLOT)
#define VMM_BOOT_STACK_TOP    (VMM_BOOT_STACK_BOTTOM + VMM_BOOT_STACK_PAGES * 0x1000ull)

/*
 * Map a stack of `pages` zeroed PMM pages in slot `slot`, check its guard
 * page is unmapped, and return the stack's top (the initial RSP). Panics on
 * a bad slot or size, a slot already in use, or no memory.
 */
uint64_t vmm_map_stack(unsigned int slot, unsigned int pages);

/*
 * Kernel allocations of mapped memory come from this area. Each one has an
 * unmapped guard page directly below it.
 */
#define VMM_ALLOC_AREA      0xffffd00000000000ull
#define VMM_ALLOC_AREA_SIZE 0x0000001000000000ull /* 64 GiB */

/*
 * Allocate `pages` pages of zeroed, writable, non-executable kernel memory at
 * a fresh address range with an unmapped guard page below it. Returns the
 * address, or 0 if there is not enough address space or physical memory (in
 * which case nothing stays allocated).
 */
uint64_t vmm_alloc_pages(unsigned int pages);

/*
 * Free an allocation from vmm_alloc_pages(): unmap the pages, return them to
 * the PMM and the range (guard page included) to the address allocator.
 * Panics if `address` and `pages` are not exactly a live allocation.
 */
void vmm_free_pages(uint64_t address, unsigned int pages);

/*
 * Device registers (memory-mapped I/O) are mapped in this area, separate from
 * the allocation area so that vmm_free_pages() can never hand device memory
 * to the PMM. Each mapping has an unmapped guard page below it.
 */
#define VMM_MMIO_AREA      0xffffd80000000000ull
#define VMM_MMIO_AREA_SIZE 0x0000001000000000ull /* 64 GiB */

/*
 * Map `pages` pages of device registers starting at the page-aligned
 * `physical_address`: writable, non-executable, and uncached (PCD and PWT,
 * which the power-on PAT makes UC), so every access reaches the device in
 * program order. Returns the virtual address. Mappings are permanent. Panics
 * on a bad argument or when the area is full. Must not be given RAM, which
 * the HHDM already maps cached.
 */
uint64_t vmm_map_mmio(uint64_t physical_address, unsigned int pages);

/*
 * User address spaces. Each has its own PML4: the lower half (below
 * VMM_USER_END) holds its user pages, the upper half is the kernel's, shared.
 *
 * The lower half's last page is never mapped: after a system call in its last
 * two bytes the kernel would return to 0x800000000000, which is not canonical,
 * and iretq then faults in the kernel, not in the program.
 */
#define VMM_USER_END 0x00007ffffffff000ull

/* A new address space with an empty user half: its PML4's physical
 * address, or 0 if there is no memory. */
uint64_t vmm_space_create(void);

/* Map a new zeroed page at `virtual_address` in the user half of `root`,
 * user-accessible, with `flags` (PTE_WRITABLE, PTE_NO_EXECUTE). Returns
 * where the kernel can write it, or 0 on failure (no memory, already
 * mapped, not in the user half). */
uint64_t vmm_space_map_new(uint64_t root, uint64_t virtual_address, uint64_t flags);

/* Map the page at `physical` there, writable and not executable, which stays
 * the caller's: vmm_space_destroy() does not free it. False on failure. */
bool vmm_space_map_shared(uint64_t root, uint64_t virtual_address, uint64_t physical);

/* Translate a user-half address of `root`, as vmm_translate() does. */
bool vmm_space_translate(uint64_t root, uint64_t virtual_address, uint64_t *physical_address,
                         uint64_t *flags);

/* Free every page and table of the user half of `root`, and `root`. If it
 * is the loaded one, the kernel's is loaded first. */
void vmm_space_destroy(uint64_t root);

/* Unmap a page of `root`'s user half, and free it unless it is a shared one;
 * false if none was mapped there. Its page table stays, for the space's lifetime. */
bool vmm_space_unmap_free(uint64_t root, uint64_t virtual_address);

/* Load address space `root` (0: the kernel's) into CR3, if not loaded. */
void vmm_space_switch(uint64_t root);

/*
 * Check the live address space once, after vmm_init(): CR3 holds the kernel
 * root; text, rodata and data have their intended permissions; and a page
 * mapped at an unused address can be written there, read back through the
 * HHDM, and unmapped again. Panics on any failure.
 */
void vmm_self_test(void);

#endif /* AUREON_MM_VMM_H */
