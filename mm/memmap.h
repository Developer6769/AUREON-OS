/*
 * mm/memmap.h - The physical memory map from the bootloader.
 *
 * Limine reports physical memory as a list of non-overlapping regions sorted
 * by base address, each with a type: usable RAM, memory the bootloader or
 * firmware still needs, the kernel image itself, and so on. The physical
 * memory manager hands out pages only from the usable regions.
 */
#ifndef AUREON_MM_MEMMAP_H
#define AUREON_MM_MEMMAP_H

#include <limine.h>
#include <stdint.h>

/* Short lowercase name of a Limine memory map entry type, e.g. "usable". */
const char *memmap_type_name(uint64_t type);

/*
 * Write every region of `map` to the serial log, one line each, then a
 * summary line with the region count and the usable total. Returns the
 * number of usable bytes.
 */
uint64_t memmap_log(const struct limine_memmap_response *map);

#endif /* AUREON_MM_MEMMAP_H */
