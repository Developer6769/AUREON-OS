/*
 * lib/acpi/dmar.h - The ACPI DMAR table: the DMA remapping units (IOMMUs) of
 * Intel VT-d, and the memory firmware wants some devices to keep reaching.
 *
 * The table comes from firmware and is not trusted: every entry is checked
 * against the table's length, and a table with a bad checksum or a malformed
 * entry is refused. Pure computation, also compiled into the host-side unit
 * tests (tests/unit/test_dmar.c).
 */
#ifndef AUREON_LIB_DMAR_H
#define AUREON_LIB_DMAR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define DMAR_MAX_RESERVED 16
#define DMAR_MAX_PATH     4

/* A device below bus `start_bus`: `path[0]` is the device and function on
 * that bus; each further step is one on the bus behind the bridge before. */
struct dmar_reserved {
    uint64_t base, limit; /* physical, the last byte included */
    uint8_t start_bus;
    uint8_t path_length;
    struct {
        uint8_t device, function;
    } path[DMAR_MAX_PATH];
};

struct dmar_info {
    /* The unit for every PCI device of segment 0 that no other unit names,
     * or, where none is said to be that (QEMU names every device instead),
     * the machine's only unit. 0 if there is none. */
    uint64_t unit_address;
    size_t other_units; /* for particular devices, such as the graphics */
    size_t reserved_count;
    struct dmar_reserved reserved[DMAR_MAX_RESERVED]; /* one per device */
    size_t dropped;                                   /* past the limits above */
};

/* Parse the whole table (header included, `length` bytes as read). False,
 * with *out unspecified, if it is not a sound DMAR table. */
bool dmar_parse(const uint8_t *table, size_t length, struct dmar_info *out);

#endif /* AUREON_LIB_DMAR_H */
