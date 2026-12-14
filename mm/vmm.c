/*
 * mm/vmm.c - Virtual memory manager. See vmm.h.
 */
#include "mm/vmm.h"

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/paging.h"
#include "drivers/serial/uart16550.h"
#include "kernel/panic.h"
#include "lib/format.h"
#include "mm/pmm.h"

#include <stddef.h>

/* Section boundaries from arch/x86_64/linker.ld. */
extern char __kernel_start[], __text_start[], __text_end[], __rodata_start[], __rodata_end[],
    __data_start[], __data_end[], __kernel_end[];

static struct page_table_context kernel_space;
static uint64_t no_execute;  /* PTE_NO_EXECUTE if EFER.NXE is set, else 0 */
static uint64_t tables_used; /* page table pages allocated, root included */

static uint64_t alloc_table(void *opaque)
{
    (void)opaque;
    const uint64_t page = pmm_alloc_page();
    if (page != PMM_NO_PAGE) {
        tables_used++;
    }
    return page;
}

static void *physical_to_virtual(void *opaque, uint64_t physical)
{
    (void)opaque;
    return pmm_physical_to_virtual(physical);
}

static uint64_t addr(const char *symbol)
{
    return (uint64_t)(uintptr_t)symbol;
}

/* Map [virtual_start, virtual_end) to physical memory starting at
 * `physical_start`. A page already mapped to the same physical page is left
 * as it is (neighbouring memory map regions can share a page). */
static uint64_t map_range(uint64_t virtual_start, uint64_t virtual_end, uint64_t physical_start,
                          uint64_t flags)
{
    uint64_t pages = 0;

    for (uint64_t va = virtual_start; va < virtual_end; va += PAGING_PAGE_SIZE) {
        const uint64_t pa = physical_start + (va - virtual_start);
        const enum page_table_result result = page_table_map(&kernel_space, va, pa, flags);
        if (result == PAGE_TABLE_ALREADY_MAPPED) {
            uint64_t existing = 0;
            page_table_translate(&kernel_space, va, &existing, NULL);
            if (existing != pa) {
                panic("vmm: conflicting mappings for one virtual page");
            }
            continue;
        }
        if (result != PAGE_TABLE_OK) {
            uart16550_write("[vmm] map failed: ");
            uart16550_write(page_table_result_name(result));
            uart16550_write("\n");
            panic("vmm: could not build the kernel page tables");
        }
        pages++;
    }
    return pages;
}

/* HHDM permissions for a memory map region type, or 0 if not mapped. */
static uint64_t hhdm_flags(uint64_t type)
{
    switch (type) {
    case LIMINE_MEMMAP_USABLE:
    case LIMINE_MEMMAP_BOOTLOADER_RECLAIMABLE:
    case LIMINE_MEMMAP_ACPI_RECLAIMABLE:
    case LIMINE_MEMMAP_ACPI_NVS:
    case LIMINE_MEMMAP_RESERVED_MAPPED:
        return PTE_PRESENT | PTE_WRITABLE | no_execute;
    case LIMINE_MEMMAP_EXECUTABLE_AND_MODULES:
        /* Writable through the kernel mapping only; never executable here. */
        return PTE_PRESENT | no_execute;
    default:
        /* Reserved, bad memory, and the framebuffer, which would need a
         * write-combining memory type (PAT) the kernel does not set up yet. */
        return 0;
    }
}

static void write_hex(const char *label, uint64_t value)
{
    char hex[FORMAT_HEX_U64_BUFFER_SIZE];

    format_hex_u64(hex, sizeof hex, value, 16);
    uart16550_write(label);
    uart16550_write(hex);
}

static void write_dec(const char *label, uint64_t value)
{
    char text[FORMAT_DEC_U64_BUFFER_SIZE];

    format_dec_u64(text, sizeof text, value);
    uart16550_write(label);
    uart16550_write(text);
}

/*
 * Check that `virtual_address` translates to the same physical address in
 * the new tables as in the ones the CPU uses now. Called before switching,
 * for every address the kernel is about to depend on.
 */
static void check_same_translation(const struct page_table_context *current,
                                   uint64_t virtual_address, const char *what)
{
    uint64_t old_physical = 0;
    uint64_t new_physical = 0;

    if (!page_table_translate(current, virtual_address, &old_physical, NULL)) {
        return; /* not mapped today either: nothing to preserve */
    }
    if (!page_table_translate(&kernel_space, virtual_address, &new_physical, NULL) ||
        new_physical != old_physical) {
        uart16550_write("[vmm] not preserved: ");
        uart16550_write(what);
        write_hex(" at ", virtual_address);
        uart16550_write("\n");
        panic("vmm: the new page tables do not map what the kernel uses");
    }
}

void vmm_init(const struct limine_memmap_response *map, uint64_t kernel_physical_base,
              uint64_t kernel_virtual_base)
{
    no_execute = (cpu_read_msr(CPU_MSR_EFER) & CPU_EFER_NXE) ? PTE_NO_EXECUTE : 0;

    if (kernel_virtual_base != addr(__kernel_start)) {
        panic("vmm: the kernel was not loaded at its linked address");
    }

    const uint64_t root = alloc_table(NULL);
    if (root == PMM_NO_PAGE) {
        panic("vmm: no memory for the top-level page table");
    }
    uint64_t *root_table = pmm_physical_to_virtual(root);
    for (unsigned int i = 0; i < PAGING_ENTRIES_PER_TABLE; i++) {
        root_table[i] = 0;
    }
    kernel_space = (struct page_table_context){
        .root = root,
        .alloc_table = alloc_table,
        .physical_to_virtual = physical_to_virtual,
        .opaque = NULL,
    };

    /* The kernel image: the virtual-to-physical offset is uniform. */
    const uint64_t to_physical = kernel_physical_base - kernel_virtual_base;
    map_range(addr(__kernel_start), addr(__text_start), addr(__kernel_start) + to_physical,
              PTE_WRITABLE | no_execute);
    map_range(addr(__text_start), addr(__text_end), addr(__text_start) + to_physical, 0);
    map_range(addr(__rodata_start), addr(__rodata_end), addr(__rodata_start) + to_physical,
              no_execute);
    map_range(addr(__data_start), addr(__data_end), addr(__data_start) + to_physical,
              PTE_WRITABLE | no_execute);

    /* The HHDM, at the offset Limine chose. */
    const uint64_t hhdm = addr(pmm_physical_to_virtual(0));
    uint64_t hhdm_pages = 0;
    for (uint64_t i = 0; i < map->entry_count; i++) {
        const struct limine_memmap_entry *entry = map->entries[i];
        if (entry == NULL || hhdm_flags(entry->type) == 0 || entry->length == 0) {
            continue;
        }
        const uint64_t start = entry->base & ~(uint64_t)(PAGING_PAGE_SIZE - 1);
        const uint64_t end = (entry->base + entry->length + PAGING_PAGE_SIZE - 1) &
                             ~(uint64_t)(PAGING_PAGE_SIZE - 1);
        hhdm_pages += map_range(hhdm + start, hhdm + end, start, hhdm_flags(entry->type));
    }

    /* Everything the kernel touches after the switch must stay where it is:
     * its code, its data, the stack it is running on, and the bootloader
     * responses it still reads. */
    const struct page_table_context current = {
        .root = cpu_read_cr3() & PTE_ADDRESS_MASK,
        .alloc_table = alloc_table,
        .physical_to_virtual = physical_to_virtual,
        .opaque = NULL,
    };
    uint64_t stack_marker = 0;
    check_same_translation(&current, addr((const char *)&stack_marker), "the current stack");
    check_same_translation(&current, (uint64_t)(uintptr_t)&vmm_init, "kernel code");
    check_same_translation(&current, (uint64_t)(uintptr_t)&kernel_space, "kernel data");
    check_same_translation(&current, (uint64_t)(uintptr_t)map, "the memory map response");
    for (uint64_t va = addr(__kernel_start); va < addr(__kernel_end); va += PAGING_PAGE_SIZE) {
        check_same_translation(&current, va, "the kernel image");
    }

    cpu_write_cr3(root);

    write_hex("[vmm] switched to kernel page tables, cr3=", cpu_read_cr3());
    uart16550_write("\n");
    write_dec("[vmm] kernel image ", (addr(__kernel_end) - addr(__kernel_start)) / 1024);
    uart16550_write(" KiB mapped W^X, HHDM ");
    write_dec("", hhdm_pages);
    write_dec(" pages, ", tables_used);
    uart16550_write(no_execute ? " page tables, NX on\n" : " page tables, NX unsupported\n");
}

enum page_table_result vmm_map_page(uint64_t virtual_address, uint64_t physical_address,
                                    uint64_t flags)
{
    if (!no_execute) {
        flags &= ~PTE_NO_EXECUTE;
    }
    const enum page_table_result result =
        page_table_map(&kernel_space, virtual_address, physical_address, flags);
    if (result == PAGE_TABLE_OK) {
        /* Not strictly needed (the CPU does not cache non-present entries),
         * but cheap, and safe against any stale translation. */
        cpu_invlpg(virtual_address);
    }
    return result;
}

enum page_table_result vmm_unmap_page(uint64_t virtual_address, uint64_t *physical_address)
{
    const enum page_table_result result =
        page_table_unmap(&kernel_space, virtual_address, physical_address);
    if (result == PAGE_TABLE_OK) {
        cpu_invlpg(virtual_address);
    }
    return result;
}

bool vmm_translate(uint64_t virtual_address, uint64_t *physical_address, uint64_t *flags)
{
    return page_table_translate(&kernel_space, virtual_address, physical_address, flags);
}

uint64_t vmm_kernel_root(void)
{
    return kernel_space.root;
}

/* Slots in the stack area; plenty for one CPU. */
#define VMM_STACK_SLOTS 64u

uint64_t vmm_map_stack(unsigned int slot, unsigned int pages)
{
    if (slot >= VMM_STACK_SLOTS || pages == 0 || pages > VMM_STACK_MAX_PAGES) {
        panic("vmm: invalid kernel stack slot or size");
    }
    const uint64_t guard = VMM_STACK_BOTTOM(slot) - PAGING_PAGE_SIZE;
    const uint64_t bottom = VMM_STACK_BOTTOM(slot);
    const uint64_t top = bottom + (uint64_t)pages * PAGING_PAGE_SIZE;

    for (uint64_t va = bottom; va < top; va += PAGING_PAGE_SIZE) {
        const uint64_t page = pmm_alloc_page();
        if (page == PMM_NO_PAGE) {
            panic("vmm: no memory for the kernel stack");
        }
        uint64_t *contents = pmm_physical_to_virtual(page);
        for (size_t i = 0; i < PAGING_PAGE_SIZE / sizeof(uint64_t); i++) {
            contents[i] = 0;
        }
        if (vmm_map_page(va, page, PTE_WRITABLE | PTE_NO_EXECUTE) != PAGE_TABLE_OK) {
            panic("vmm: could not map the kernel stack (slot already in use?)");
        }
    }
    /* The guard page must stay unmapped: that is the whole point. */
    if (page_table_translate(&kernel_space, guard, NULL, NULL)) {
        panic("vmm: the kernel stack guard page is mapped");
    }
    return top;
}

/* An unused kernel address: 64 TiB above the HHDM base, far past any RAM it
 * maps, and below the kernel image. */
#define VMM_TEST_ADDRESS 0xffffc00000000000ull

/* Panic unless `address` is mapped with exactly the writable and
 * no-execute bits in `expected`. */
static void check_permissions(uint64_t address, uint64_t expected, const char *what)
{
    uint64_t flags = 0;
    const uint64_t mask = PTE_WRITABLE | PTE_NO_EXECUTE;

    if (!page_table_translate(&kernel_space, address, NULL, &flags) ||
        (flags & mask) != (expected & mask)) {
        uart16550_write("[vmm] wrong permissions: ");
        uart16550_write(what);
        uart16550_write("\n");
        panic("VMM self-test: a kernel section has the wrong permissions");
    }
}

void vmm_self_test(void)
{
    if ((cpu_read_cr3() & PTE_ADDRESS_MASK) != kernel_space.root) {
        panic("VMM self-test: CR3 does not hold the kernel page tables");
    }

    check_permissions(addr(__text_start), 0, "text");
    check_permissions(addr(__rodata_start), no_execute, "rodata");
    check_permissions(addr(__data_start), PTE_WRITABLE | no_execute, "data");
    check_permissions(addr(__kernel_start), PTE_WRITABLE | no_execute, "limine requests");

    const uint64_t page = pmm_alloc_page();
    if (page == PMM_NO_PAGE) {
        panic("VMM self-test: no page to map");
    }
    if (page_table_translate(&kernel_space, VMM_TEST_ADDRESS, NULL, NULL)) {
        panic("VMM self-test: the test address is already mapped");
    }
    if (vmm_map_page(VMM_TEST_ADDRESS, page, PTE_WRITABLE | PTE_NO_EXECUTE) != PAGE_TABLE_OK) {
        panic("VMM self-test: mapping the test page failed");
    }

    /* Write through the new mapping, read through the HHDM: both must reach
     * the same physical page. */
    volatile uint64_t *const mapped = (volatile uint64_t *)(uintptr_t)VMM_TEST_ADDRESS;
    volatile uint64_t *const direct = pmm_physical_to_virtual(page);
    const size_t words = PAGING_PAGE_SIZE / sizeof(uint64_t);
    for (size_t i = 0; i < words; i++) {
        mapped[i] = 0xc0ffee0000000000ull | i;
    }
    for (size_t i = 0; i < words; i++) {
        if (direct[i] != (0xc0ffee0000000000ull | i)) {
            panic("VMM self-test: the mapping does not reach the mapped page");
        }
    }

    uint64_t unmapped = 0;
    if (vmm_unmap_page(VMM_TEST_ADDRESS, &unmapped) != PAGE_TABLE_OK || unmapped != page ||
        page_table_translate(&kernel_space, VMM_TEST_ADDRESS, NULL, NULL)) {
        panic("VMM self-test: unmapping the test page failed");
    }
    pmm_free_page(page);

    uart16550_write("[vmm] self-test: CR3 in use, sections W^X, page mapped, written, "
                    "read back and unmapped\n");
}
