/*
 * mm/vmm.c - Virtual memory manager. See vmm.h.
 */
#include "mm/vmm.h"

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/paging.h"
#include "arch/x86_64/smp.h"
#include "arch/x86_64/spinlock.h"
#include "kernel/panic.h"
#include "kernel/ui/console.h"
#include "lib/format.h"
#include "lib/string.h"
#include "mm/pmm.h"
#include "mm/va_range.h"

#include <stddef.h>

/* Guards what follows against other threads and other CPUs. */
static struct spinlock vmm_lock = SPINLOCK_INIT("vmm: lock taken twice on one CPU");

/* Section boundaries from arch/x86_64/linker.ld. */
extern char __kernel_start[], __text_start[], __text_end[], __rodata_start[], __rodata_end[],
    __data_start[], __data_end[], __kernel_end[];

static struct page_table_context kernel_space;
static uint64_t no_execute;  /* PTE_NO_EXECUTE if EFER.NXE is set, else 0 */
static uint64_t tables_used; /* page table pages allocated, root included */

/* Free list storage for the allocation area. Each separate hole in the
 * area's free space takes one entry. */
#define VMM_ALLOC_RANGES 256u
static struct va_free_range alloc_ranges[VMM_ALLOC_RANGES];
static struct va_range_allocator alloc_area;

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
            console_write("[vmm] map failed: ");
            console_write(page_table_result_name(result));
            console_write("\n");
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
    console_write(label);
    console_write(hex);
}

static void write_dec(const char *label, uint64_t value)
{
    char text[FORMAT_DEC_U64_BUFFER_SIZE];

    format_dec_u64(text, sizeof text, value);
    console_write(label);
    console_write(text);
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
        console_write("[vmm] not preserved: ");
        console_write(what);
        write_hex(" at ", virtual_address);
        console_write("\n");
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
    if (!va_range_init(&alloc_area, alloc_ranges, VMM_ALLOC_RANGES, VMM_ALLOC_AREA,
                       VMM_ALLOC_AREA_SIZE)) {
        panic("vmm: could not set up the kernel address allocator");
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

    /* Give every kernel-half slot of the PML4 its table now, so the user
     * address spaces, which copy these slots, see all later kernel
     * mappings too. */
    for (unsigned int i = PAGING_ENTRIES_PER_TABLE / 2; i < PAGING_ENTRIES_PER_TABLE; i++) {
        if (!paging_entry_present(root_table[i])) {
            const uint64_t table = alloc_table(NULL);
            if (table == PMM_NO_PAGE) {
                panic("vmm: no memory for the kernel half's page tables");
            }
            uint64_t *entries = pmm_physical_to_virtual(table);
            for (unsigned int j = 0; j < PAGING_ENTRIES_PER_TABLE; j++) {
                entries[j] = 0;
            }
            root_table[i] = paging_make_entry(table, PTE_PRESENT | PTE_WRITABLE);
        }
    }

    cpu_write_cr3(root);

    write_hex("[vmm] switched to kernel page tables, cr3=", cpu_read_cr3());
    console_write("\n");
    write_dec("[vmm] kernel image ", (addr(__kernel_end) - addr(__kernel_start)) / 1024);
    console_write(" KiB mapped W^X, HHDM ");
    write_dec("", hhdm_pages);
    write_dec(" pages, ", tables_used);
    console_write(no_execute ? " page tables, NX on\n" : " page tables, NX unsupported\n");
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
        smp_tlb_flush(virtual_address); /* every CPU may have it cached */
    }
    return result;
}

bool vmm_translate(uint64_t virtual_address, uint64_t *physical_address, uint64_t *flags)
{
    return page_table_translate(&kernel_space, virtual_address, physical_address, flags);
}

uint64_t vmm_space_create(void)
{
    const bool enabled = spin_lock_irqsave(&vmm_lock);
    const uint64_t root = alloc_table(NULL);
    if (root != PMM_NO_PAGE) {
        uint64_t *entries = pmm_physical_to_virtual(root);
        const uint64_t *kernel = pmm_physical_to_virtual(kernel_space.root);
        for (unsigned int i = 0; i < PAGING_ENTRIES_PER_TABLE; i++) {
            entries[i] = i < PAGING_ENTRIES_PER_TABLE / 2 ? 0 : kernel[i];
        }
    }
    spin_unlock_irqrestore(&vmm_lock, enabled);
    return root;
}

static struct page_table_context space_context(uint64_t root)
{
    return (struct page_table_context){
        .root = root,
        .alloc_table = alloc_table,
        .physical_to_virtual = physical_to_virtual,
        .opaque = NULL,
    };
}

uint64_t vmm_space_map_new(uint64_t root, uint64_t virtual_address, uint64_t flags)
{
    if (virtual_address >= VMM_USER_END) {
        return 0;
    }
    if (!no_execute) {
        flags &= ~PTE_NO_EXECUTE;
    }
    const bool enabled = spin_lock_irqsave(&vmm_lock);
    const struct page_table_context context = space_context(root);
    const uint64_t page = pmm_alloc_page();
    uint64_t *contents = NULL;
    if (page != PMM_NO_PAGE) {
        contents = pmm_physical_to_virtual(page);
        memset(contents, 0, PAGING_PAGE_SIZE);
        if (page_table_map(&context, virtual_address, page, flags | PTE_USER) != PAGE_TABLE_OK) {
            pmm_free_page(page);
            contents = NULL;
        }
    }
    spin_unlock_irqrestore(&vmm_lock, enabled);
    return (uint64_t)(uintptr_t)contents;
}

bool vmm_space_map_shared(uint64_t root, uint64_t virtual_address, uint64_t physical)
{
    if (virtual_address >= VMM_USER_END) {
        return false;
    }
    const uint64_t flags = PTE_WRITABLE | PTE_USER | PTE_SHARED | (no_execute ? PTE_NO_EXECUTE : 0);
    const bool enabled = spin_lock_irqsave(&vmm_lock);
    const struct page_table_context context = space_context(root);
    const bool mapped = page_table_map(&context, virtual_address, physical, flags) == PAGE_TABLE_OK;
    spin_unlock_irqrestore(&vmm_lock, enabled);
    return mapped;
}

bool vmm_space_translate(uint64_t root, uint64_t virtual_address, uint64_t *physical_address,
                         uint64_t *flags)
{
    if (virtual_address >= VMM_USER_END) {
        return false;
    }
    const struct page_table_context context = space_context(root);
    return page_table_translate(&context, virtual_address, physical_address, flags);
}

/* Free the tables (and, at level 1, the pages) below `table`. */
static void free_level(uint64_t table, unsigned int level, unsigned int entries)
{
    uint64_t *e = pmm_physical_to_virtual(table);
    for (unsigned int i = 0; i < entries; i++) {
        if (!paging_entry_present(e[i])) {
            continue;
        }
        if (level > 1) {
            free_level(paging_entry_address(e[i]), level - 1, PAGING_ENTRIES_PER_TABLE);
        } else if ((e[i] & PTE_SHARED) == 0) {
            pmm_free_page(paging_entry_address(e[i]));
        }
    }
    pmm_free_page(table);
    tables_used--;
}

/* The root each CPU has loaded (vmm_space_switch()), so that a change to
 * an address space reaches the TLBs that may hold it. */
static uint64_t loaded_root[SMP_CPU_MAX];

/* Whether a CPU other than this one has `root` loaded. Interrupts are off. */
static bool loaded_elsewhere(uint64_t root)
{
    /* After the page table change: a CPU that loads `root` from here on
     * reads the changed tables, and one that loaded it before is seen. */
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    const unsigned int self = smp_cpu_index();
    for (unsigned int i = 0; i < SMP_CPU_MAX; i++) {
        if (i != self && __atomic_load_n(&loaded_root[i], __ATOMIC_SEQ_CST) == root) {
            return true;
        }
    }
    return false;
}

bool vmm_space_unmap_free(uint64_t root, uint64_t virtual_address)
{
    if (virtual_address >= VMM_USER_END) {
        return false;
    }
    const bool enabled = spin_lock_irqsave(&vmm_lock);
    const struct page_table_context context = space_context(root);
    uint64_t physical = 0, flags = 0;
    (void)page_table_translate(&context, virtual_address, NULL, &flags);
    const bool unmapped = page_table_unmap(&context, virtual_address, &physical) == PAGE_TABLE_OK;
    if (unmapped) {
        /* Only CPUs with the space loaded can hold the translation: a CR3
         * load drops every user one (no PCIDs, no global user pages). */
        if (loaded_elsewhere(root)) {
            smp_tlb_flush(virtual_address); /* here too */
        } else if ((cpu_read_cr3() & PTE_ADDRESS_MASK) == root) {
            cpu_invlpg(virtual_address);
        }
        if ((flags & PTE_SHARED) == 0) {
            pmm_free_page(physical);
        }
    }
    spin_unlock_irqrestore(&vmm_lock, enabled);
    return unmapped;
}

void vmm_space_destroy(uint64_t root)
{
    if (root == 0 || root == kernel_space.root) {
        return;
    }
    const bool enabled = spin_lock_irqsave(&vmm_lock);
    if (loaded_elsewhere(root)) {
        panic("vmm: an address space was destroyed while another CPU has it loaded");
    }
    if ((cpu_read_cr3() & PTE_ADDRESS_MASK) == root) {
        __atomic_store_n(&loaded_root[smp_cpu_index()], kernel_space.root, __ATOMIC_SEQ_CST);
        cpu_write_cr3(kernel_space.root);
    }
    /* Only the user half: the kernel half's tables are shared. */
    free_level(root, 4, PAGING_ENTRIES_PER_TABLE / 2);
    spin_unlock_irqrestore(&vmm_lock, enabled);
}

void vmm_space_switch(uint64_t root)
{
    if (root == 0) {
        root = kernel_space.root;
    }
    const bool enabled = cpu_interrupts_save(); /* stay on this CPU */
    /* Recorded before the load: see loaded_elsewhere(). */
    __atomic_store_n(&loaded_root[smp_cpu_index()], root, __ATOMIC_SEQ_CST);
    if ((cpu_read_cr3() & PTE_ADDRESS_MASK) != root) {
        cpu_write_cr3(root);
    }
    cpu_interrupts_restore(enabled);
}

/* Slots in the stack area: the boot CPU's stack and its IST stacks use
 * the first few (the other CPUs' stacks come from vmm_alloc_pages()). */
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
        memset(contents, 0, PAGING_PAGE_SIZE);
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

/* Unmap `count` pages from `address` and return them to the PMM. */
static void unmap_and_free(uint64_t address, unsigned int count)
{
    for (unsigned int i = 0; i < count; i++) {
        uint64_t physical = 0;
        if (vmm_unmap_page(address + (uint64_t)i * PAGING_PAGE_SIZE, &physical) != PAGE_TABLE_OK) {
            panic("vmm_free_pages: a page of the allocation is not mapped");
        }
        pmm_free_page(physical);
    }
}

/* The kernel's page tables and the allocation area are shared by every
 * thread on every CPU: vmm_alloc_pages(), vmm_free_pages() and
 * vmm_map_mmio() hold vmm_lock, with interrupts off, whoever calls them. */
static uint64_t alloc_pages(unsigned int pages)
{
    if (pages == 0 || pages >= VMM_ALLOC_AREA_SIZE / PAGING_PAGE_SIZE) {
        return 0;
    }
    const uint64_t range_size = ((uint64_t)pages + 1) * PAGING_PAGE_SIZE;
    const uint64_t range = va_range_alloc(&alloc_area, range_size);
    if (range == VA_RANGE_NONE) {
        return 0;
    }
    const uint64_t address = range + PAGING_PAGE_SIZE; /* above the guard page */

    for (unsigned int i = 0; i < pages; i++) {
        const uint64_t page = pmm_alloc_page();
        if (page == PMM_NO_PAGE) {
            /* Give back everything taken so far. */
            unmap_and_free(address, i);
            va_range_free(&alloc_area, range, range_size);
            return 0;
        }
        uint64_t *contents = pmm_physical_to_virtual(page);
        memset(contents, 0, PAGING_PAGE_SIZE);
        const enum page_table_result mapped = vmm_map_page(address + (uint64_t)i * PAGING_PAGE_SIZE,
                                                           page, PTE_WRITABLE | PTE_NO_EXECUTE);
        if (mapped == PAGE_TABLE_NO_MEMORY) { /* none left for a page table */
            pmm_free_page(page);
            unmap_and_free(address, i);
            va_range_free(&alloc_area, range, range_size);
            return 0;
        }
        if (mapped != PAGE_TABLE_OK) {
            panic("vmm_alloc_pages: a fresh address range was already mapped");
        }
    }
    return address;
}

uint64_t vmm_alloc_pages(unsigned int pages)
{
    const bool enabled = spin_lock_irqsave(&vmm_lock);
    const uint64_t address = alloc_pages(pages);
    spin_unlock_irqrestore(&vmm_lock, enabled);
    return address;
}

static void free_pages(uint64_t address, unsigned int pages)
{
    if (pages == 0 || address % PAGING_PAGE_SIZE != 0 ||
        address < VMM_ALLOC_AREA + PAGING_PAGE_SIZE) {
        panic("vmm_free_pages: not an allocation from vmm_alloc_pages");
    }
    /*
     * Validate before changing anything. Allocations sit back to back as
     * [guard][pages][guard][pages]..., and free space is unmapped, so a live
     * allocation is exactly: an unmapped page, `pages` mapped pages, and an
     * unmapped page after them. A wrong address or count fails one of these.
     */
    const uint64_t range = address - PAGING_PAGE_SIZE;
    const uint64_t end = address + (uint64_t)pages * PAGING_PAGE_SIZE;
    if (end > VMM_ALLOC_AREA + VMM_ALLOC_AREA_SIZE ||
        page_table_translate(&kernel_space, range, NULL, NULL) ||
        (end < VMM_ALLOC_AREA + VMM_ALLOC_AREA_SIZE &&
         page_table_translate(&kernel_space, end, NULL, NULL))) {
        panic("vmm_free_pages: not an allocation from vmm_alloc_pages");
    }
    for (uint64_t va = address; va < end; va += PAGING_PAGE_SIZE) {
        if (!page_table_translate(&kernel_space, va, NULL, NULL)) {
            panic("vmm_free_pages: not an allocation from vmm_alloc_pages");
        }
    }
    unmap_and_free(address, pages);
    /* shortcut: with VMM_ALLOC_RANGES holes there is no entry for one more, and
     * its addresses (not its memory) are lost, out of 64 GiB; keep the holes in
     * a tree when a machine runs long enough to use that up. */
    if (!va_range_free(&alloc_area, range, ((uint64_t)pages + 1) * PAGING_PAGE_SIZE) &&
        alloc_area.count < alloc_area.capacity) {
        panic("vmm_free_pages: the address range was not allocated");
    }
}

void vmm_free_pages(uint64_t address, unsigned int pages)
{
    const bool enabled = spin_lock_irqsave(&vmm_lock);
    free_pages(address, pages);
    spin_unlock_irqrestore(&vmm_lock, enabled);
}

/* The next free address in the MMIO area, guard page included. Mappings are
 * never removed, so a bump pointer is all the area needs. */
static uint64_t mmio_next = VMM_MMIO_AREA;

static uint64_t map_mmio(uint64_t physical_address, unsigned int pages)
{
    /* The mask test rejects both an unaligned address and one beyond the
     * 52-bit physical address space. */
    if (pages == 0 || (physical_address & ~PTE_ADDRESS_MASK) != 0) {
        panic("vmm_map_mmio: bad physical address or size");
    }
    const uint64_t range_size = ((uint64_t)pages + 1) * PAGING_PAGE_SIZE;
    if (range_size > VMM_MMIO_AREA + VMM_MMIO_AREA_SIZE - mmio_next) {
        panic("vmm_map_mmio: the MMIO area is full");
    }
    const uint64_t address = mmio_next + PAGING_PAGE_SIZE; /* above the guard page */
    mmio_next += range_size;

    for (unsigned int i = 0; i < pages; i++) {
        const uint64_t offset = (uint64_t)i * PAGING_PAGE_SIZE;
        if (vmm_map_page(address + offset, physical_address + offset,
                         PTE_WRITABLE | PTE_CACHE_DISABLE | PTE_WRITE_THROUGH | PTE_NO_EXECUTE) !=
            PAGE_TABLE_OK) {
            panic("vmm_map_mmio: a fresh address was already mapped");
        }
    }
    return address;
}

uint64_t vmm_map_mmio(uint64_t physical_address, unsigned int pages)
{
    const bool enabled = spin_lock_irqsave(&vmm_lock);
    const uint64_t address = map_mmio(physical_address, pages);
    spin_unlock_irqrestore(&vmm_lock, enabled);
    return address;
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
        console_write("[vmm] wrong permissions: ");
        console_write(what);
        console_write("\n");
        panic("VMM self-test: a kernel section has the wrong permissions");
    }
}

/*
 * Exercise vmm_alloc_pages(): a 3-page allocation is zeroed, writable, has an
 * unmapped guard page below it and nothing mapped right above it; freeing it
 * restores the PMM's free count and the address range, which the next
 * allocation of the same size reuses. Page tables created for the area
 * also come from the PMM and are never freed, so they are counted apart.
 */
static void alloc_self_test(void)
{
    const uint64_t pmm_free_before = pmm_free_page_count();
    const uint64_t tables_before = tables_used;
    const uint64_t area_free_before = alloc_area.free_bytes;
    const unsigned int pages = 3;
    const uint64_t first = vmm_alloc_pages(pages);

    if (first == 0) {
        panic("VMM allocator self-test: allocation failed");
    }
    const uint64_t end = first + pages * PAGING_PAGE_SIZE;
    if (page_table_translate(&kernel_space, first - PAGING_PAGE_SIZE, NULL, NULL) ||
        page_table_translate(&kernel_space, end, NULL, NULL)) {
        panic("VMM allocator self-test: memory around the allocation is mapped");
    }
    volatile uint64_t *const words = (volatile uint64_t *)(uintptr_t)first;
    const size_t count = pages * PAGING_PAGE_SIZE / sizeof(uint64_t);
    for (size_t i = 0; i < count; i++) {
        if (words[i] != 0) {
            panic("VMM allocator self-test: memory was not zeroed");
        }
        words[i] = 0xa110c00000000000ull | i;
    }
    for (size_t i = 0; i < count; i++) {
        if (words[i] != (0xa110c00000000000ull | i)) {
            panic("VMM allocator self-test: memory did not keep its contents");
        }
    }
    const uint64_t new_tables = tables_used - tables_before;
    if (pmm_free_page_count() != pmm_free_before - pages - new_tables) {
        panic("VMM allocator self-test: wrong number of physical pages used");
    }

    vmm_free_pages(first, pages);
    if (pmm_free_page_count() != pmm_free_before - new_tables ||
        alloc_area.free_bytes != area_free_before ||
        page_table_translate(&kernel_space, first, NULL, NULL)) {
        panic("VMM allocator self-test: freeing did not give everything back");
    }
    const uint64_t second = vmm_alloc_pages(pages);
    if (second != first) {
        panic("VMM allocator self-test: the freed range was not reused");
    }
    vmm_free_pages(second, pages);

    char hex[FORMAT_HEX_U64_BUFFER_SIZE];
    format_hex_u64(hex, sizeof hex, first, 16);
    console_write("[vmm] allocator self-test: 3 pages at ");
    console_write(hex);
    console_write(" zeroed, guarded, written, freed and reused\n");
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

    console_write("[vmm] self-test: CR3 in use, sections W^X, page mapped, written, "
                  "read back and unmapped\n");

    alloc_self_test();
}
