/*
 * mm/pmm.c - Physical memory manager. See pmm.h.
 */
#include "mm/pmm.h"

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/spinlock.h"

#include "kernel/console.h"
#include "kernel/panic.h"
#include "lib/format.h"
#include "mm/page_bitmap.h"

#include <stdbool.h>
#include <stddef.h>

/* Guards what follows against other threads and other CPUs. */
static struct spinlock pmm_lock = SPINLOCK_INIT("pmm: lock taken twice on one CPU");

#define BYTES_PER_KIB 1024u

static struct page_bitmap bitmap;
static uint64_t hhdm_offset;

static uint64_t align_down(uint64_t value)
{
    return value & ~(uint64_t)(PMM_PAGE_SIZE - 1);
}

/* Round up to a page boundary; UINT64_MAX if that would overflow. */
static uint64_t align_up(uint64_t value)
{
    if (value > UINT64_MAX - (PMM_PAGE_SIZE - 1)) {
        return UINT64_MAX;
    }
    return align_down(value + PMM_PAGE_SIZE - 1);
}

/* Regions the allocator tracks: free now, or (later) reclaimable. */
static bool is_tracked(uint64_t type)
{
    return type == LIMINE_MEMMAP_USABLE || type == LIMINE_MEMMAP_BOOTLOADER_RECLAIMABLE;
}

/* Region end (exclusive), saturating instead of wrapping past 2^64. */
static uint64_t region_end(const struct limine_memmap_entry *entry)
{
    return entry->length > UINT64_MAX - entry->base ? UINT64_MAX : entry->base + entry->length;
}

/* Memory that the kernel uses or may hand out, copied from the map at
 * pmm_init() (the map itself lives in reclaimable memory). */
#define RAM_RANGES_MAX 64u
static struct {
    uint64_t base, end;
} ram_ranges[RAM_RANGES_MAX];
static uint64_t ram_range_count;
static uint64_t ram_end;           /* end of the highest such range */
static bool ram_ranges_overflowed; /* then everything below ram_end counts */

static bool is_kernel_ram(uint64_t type)
{
    return type == LIMINE_MEMMAP_USABLE || type == LIMINE_MEMMAP_BOOTLOADER_RECLAIMABLE ||
           type == LIMINE_MEMMAP_EXECUTABLE_AND_MODULES || type == LIMINE_MEMMAP_FRAMEBUFFER;
}

static void record_ram_ranges(const struct limine_memmap_response *map)
{
    for (uint64_t i = 0; i < map->entry_count; i++) {
        const struct limine_memmap_entry *entry = map->entries[i];
        if (entry == NULL || !is_kernel_ram(entry->type)) {
            continue;
        }
        const uint64_t end = region_end(entry);
        ram_end = end > ram_end ? end : ram_end;
        if (ram_range_count == RAM_RANGES_MAX) {
            ram_ranges_overflowed = true;
            continue;
        }
        ram_ranges[ram_range_count].base = entry->base;
        ram_ranges[ram_range_count].end = end;
        ram_range_count++;
    }
}

bool pmm_is_kernel_ram(uint64_t physical_address, uint64_t length)
{
    if (length == 0) {
        return false;
    }
    const uint64_t last =
        length - 1 > UINT64_MAX - physical_address ? UINT64_MAX : physical_address + length - 1;
    if (ram_ranges_overflowed && physical_address < ram_end) {
        return true;
    }
    for (uint64_t i = 0; i < ram_range_count; i++) {
        if (physical_address < ram_ranges[i].end && last >= ram_ranges[i].base) {
            return true;
        }
    }
    return false;
}

void *pmm_physical_to_virtual(uint64_t physical_address)
{
    return (void *)(uintptr_t)(hhdm_offset + physical_address);
}

static void write_dec(const char *label, uint64_t value)
{
    char text[FORMAT_DEC_U64_BUFFER_SIZE];

    format_dec_u64(text, sizeof text, value);
    console_write(label);
    console_write(text);
}

void pmm_init(const struct limine_memmap_response *map, uint64_t hhdm)
{
    hhdm_offset = hhdm;
    record_ram_ranges(map);

    /* Track every page up to the end of the highest tracked region. */
    uint64_t highest_end = 0;
    for (uint64_t i = 0; i < map->entry_count; i++) {
        const struct limine_memmap_entry *entry = map->entries[i];
        if (entry != NULL && is_tracked(entry->type) && region_end(entry) > highest_end) {
            highest_end = region_end(entry);
        }
    }
    const uint64_t page_count = align_down(highest_end) / PMM_PAGE_SIZE;
    const uint64_t bitmap_bytes = PAGE_BITMAP_WORDS(page_count) * sizeof(uint64_t);
    const uint64_t bitmap_reserved = align_up(bitmap_bytes);

    /* Place the bitmap at the start of the first usable region it fits in. */
    uint64_t bitmap_physical = PMM_NO_PAGE;
    for (uint64_t i = 0; i < map->entry_count; i++) {
        const struct limine_memmap_entry *entry = map->entries[i];
        if (entry == NULL || entry->type != LIMINE_MEMMAP_USABLE) {
            continue;
        }
        /* Skip page 0: it is never handed out, and 0 means "no page". */
        uint64_t start = align_up(entry->base);
        if (start == 0) {
            start = PMM_PAGE_SIZE;
        }
        const uint64_t end = align_down(region_end(entry));
        if (start < end && end - start >= bitmap_reserved) {
            bitmap_physical = start;
            break;
        }
    }
    if (bitmap_physical == PMM_NO_PAGE) {
        panic("no usable region is large enough for the page bitmap");
    }

    page_bitmap_init(&bitmap, pmm_physical_to_virtual(bitmap_physical), page_count);

    /* Free whole pages inside usable regions; partial pages stay used. */
    for (uint64_t i = 0; i < map->entry_count; i++) {
        const struct limine_memmap_entry *entry = map->entries[i];
        if (entry == NULL || entry->type != LIMINE_MEMMAP_USABLE) {
            continue;
        }
        const uint64_t start = align_up(entry->base);
        const uint64_t end = align_down(region_end(entry));
        if (start < end) {
            page_bitmap_free_range(&bitmap, start / PMM_PAGE_SIZE, (end - start) / PMM_PAGE_SIZE);
        }
    }
    page_bitmap_reserve_range(&bitmap, 0, 1);
    page_bitmap_reserve_range(&bitmap, bitmap_physical / PMM_PAGE_SIZE,
                              bitmap_reserved / PMM_PAGE_SIZE);

    char hex[FORMAT_HEX_U64_BUFFER_SIZE];
    format_hex_u64(hex, sizeof hex, bitmap_physical, 16);
    write_dec("[pmm] tracking ", page_count);
    write_dec(" pages, bitmap ", bitmap_reserved / BYTES_PER_KIB);
    console_write(" KiB at ");
    console_write(hex);
    write_dec(", free ", bitmap.free_count * (PMM_PAGE_SIZE / BYTES_PER_KIB));
    console_write(" KiB\n");

    if (bitmap.free_count == 0) {
        panic("no free physical pages after setting up the allocator");
    }
}

/* Bootloader-reclaimable regions handled at most; QEMU reports 9. Any more
 * are left in use and reported, which wastes memory but is safe. */
#define PMM_MAX_RECLAIM_RANGES 64u

void pmm_reclaim_bootloader_memory(const struct limine_memmap_response *map)
{
    struct {
        uint64_t start;
        uint64_t end;
    } ranges[PMM_MAX_RECLAIM_RANGES];
    uint64_t count = 0;
    uint64_t skipped = 0;

    /* Copy first: the entries are themselves in reclaimable memory. */
    for (uint64_t i = 0; i < map->entry_count; i++) {
        const struct limine_memmap_entry *entry = map->entries[i];
        if (entry == NULL || entry->type != LIMINE_MEMMAP_BOOTLOADER_RECLAIMABLE) {
            continue;
        }
        if (count == PMM_MAX_RECLAIM_RANGES) {
            skipped++;
            continue;
        }
        ranges[count].start = align_up(entry->base);
        ranges[count].end = align_down(region_end(entry));
        count++;
    }

    const uint64_t free_before = bitmap.free_count;
    for (uint64_t i = 0; i < count; i++) {
        if (ranges[i].start < ranges[i].end) {
            page_bitmap_free_range(&bitmap, ranges[i].start / PMM_PAGE_SIZE,
                                   (ranges[i].end - ranges[i].start) / PMM_PAGE_SIZE);
        }
    }
    /* Page 0 can be bootloader-reclaimable, but must never be handed out. */
    page_bitmap_reserve_range(&bitmap, 0, 1);

    write_dec("[pmm] reclaimed ",
              (bitmap.free_count - free_before) * (PMM_PAGE_SIZE / BYTES_PER_KIB));
    write_dec(" KiB of bootloader memory from ", count);
    write_dec(" regions, free ", bitmap.free_count * (PMM_PAGE_SIZE / BYTES_PER_KIB));
    console_write(" KiB\n");
    if (skipped != 0) {
        write_dec("[pmm] warning: ", skipped);
        console_write(" reclaimable regions not reclaimed (too many)\n");
    }
}

/*
 * The bitmap is shared by every thread, and callers such as the desktop
 * allocate with interrupts on: each change runs with interrupts off, so a
 * thread preempted in the middle of a search cannot be handed a page that
 * another thread took meanwhile (one CPU; see docs/MEMORY.md).
 */
uint64_t pmm_alloc_page(void)
{
    const bool enabled = spin_lock_irqsave(&pmm_lock);
    const uint64_t page = page_bitmap_alloc(&bitmap);
    spin_unlock_irqrestore(&pmm_lock, enabled);
    return page == PAGE_BITMAP_NONE ? PMM_NO_PAGE : page * PMM_PAGE_SIZE;
}

uint64_t pmm_alloc_pages(uint64_t count)
{
    const bool enabled = spin_lock_irqsave(&pmm_lock);
    const uint64_t page = page_bitmap_alloc_range(&bitmap, count);
    spin_unlock_irqrestore(&pmm_lock, enabled);
    return page == PAGE_BITMAP_NONE ? PMM_NO_PAGE : page * PMM_PAGE_SIZE;
}

void pmm_free_page(uint64_t physical_address)
{
    if (physical_address % PMM_PAGE_SIZE != 0) {
        panic("pmm_free_page: address is not page-aligned");
    }
    const bool enabled = spin_lock_irqsave(&pmm_lock);
    const bool freed = physical_address != PMM_NO_PAGE &&
                       page_bitmap_free(&bitmap, physical_address / PMM_PAGE_SIZE);
    spin_unlock_irqrestore(&pmm_lock, enabled);
    if (!freed) {
        panic("pmm_free_page: page is not in use (double free or untracked page)");
    }
}

uint64_t pmm_tracked_page_count(void)
{
    return bitmap.page_count;
}

uint64_t pmm_free_page_count(void)
{
    return bitmap.free_count;
}
