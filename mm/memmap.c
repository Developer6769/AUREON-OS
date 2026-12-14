/*
 * mm/memmap.c - The physical memory map from the bootloader. See memmap.h.
 */
#include "mm/memmap.h"

#include "drivers/serial/uart16550.h"
#include "lib/format.h"

#include <stddef.h>

#define BYTES_PER_KIB 1024u

const char *memmap_type_name(uint64_t type)
{
    switch (type) {
    case LIMINE_MEMMAP_USABLE:
        return "usable";
    case LIMINE_MEMMAP_RESERVED:
        return "reserved";
    case LIMINE_MEMMAP_ACPI_RECLAIMABLE:
        return "acpi-reclaimable";
    case LIMINE_MEMMAP_ACPI_NVS:
        return "acpi-nvs";
    case LIMINE_MEMMAP_BAD_MEMORY:
        return "bad-memory";
    case LIMINE_MEMMAP_BOOTLOADER_RECLAIMABLE:
        return "bootloader-reclaimable";
    case LIMINE_MEMMAP_EXECUTABLE_AND_MODULES:
        return "kernel-and-modules";
    case LIMINE_MEMMAP_FRAMEBUFFER:
        return "framebuffer";
    case LIMINE_MEMMAP_RESERVED_MAPPED:
        return "reserved-mapped";
    default:
        return "unknown";
    }
}

/* Write "<label><value in decimal>". */
static void write_dec(const char *label, uint64_t value)
{
    char text[FORMAT_DEC_U64_BUFFER_SIZE];

    format_dec_u64(text, sizeof text, value);
    uart16550_write(label);
    uart16550_write(text);
}

/* "[memmap] 0x<base>-0x<last byte> <size> KiB <type>" */
static void log_entry(const struct limine_memmap_entry *entry)
{
    char hex[FORMAT_HEX_U64_BUFFER_SIZE];

    uart16550_write("[memmap] ");
    format_hex_u64(hex, sizeof hex, entry->base, 16);
    uart16550_write(hex);
    uart16550_write("-");
    /* The last byte, not one past it: a region ending at 2^64 cannot be
     * written as an exclusive bound. A zero length shows as base-1. */
    format_hex_u64(hex, sizeof hex, entry->base + entry->length - 1, 16);
    uart16550_write(hex);
    write_dec(" ", entry->length / BYTES_PER_KIB);
    uart16550_write(" KiB ");
    uart16550_write(memmap_type_name(entry->type));
    uart16550_write("\n");
}

uint64_t memmap_log(const struct limine_memmap_response *map)
{
    uint64_t usable_bytes = 0;

    for (uint64_t i = 0; i < map->entry_count; i++) {
        const struct limine_memmap_entry *entry = map->entries[i];
        if (entry == NULL) {
            continue;
        }
        log_entry(entry);
        if (entry->type == LIMINE_MEMMAP_USABLE) {
            usable_bytes += entry->length;
        }
    }

    write_dec("[memmap] ", map->entry_count);
    write_dec(" regions, usable ", usable_bytes / BYTES_PER_KIB);
    uart16550_write(" KiB\n");
    return usable_bytes;
}
