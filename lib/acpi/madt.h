/*
 * lib/acpi/madt.h - The ACPI MADT ("APIC" table): the processors' local APICs,
 * the I/O APICs, and how legacy IRQs map to global system interrupts.
 *
 * The table comes from firmware and is not trusted: every entry is checked
 * against the table's length, and a table with a bad checksum or a
 * malformed entry is refused. Pure computation, also compiled into the
 * host-side unit tests (tests/unit/test_madt.c).
 */
#ifndef AUREON_LIB_MADT_H
#define AUREON_LIB_MADT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MADT_MAX_CPUS      64
#define MADT_MAX_IOAPICS   8
#define MADT_MAX_OVERRIDES 16

#define MADT_FLAG_PCAT_COMPAT 1u /* legacy 8259 PICs are present too */

struct madt_cpu {
    uint32_t apic_id;
    uint32_t processor_uid;
    bool enabled;        /* usable now */
    bool online_capable; /* disabled, but can be brought online */
};

struct madt_ioapic {
    uint8_t id;
    uint32_t address;  /* physical, of its registers */
    uint32_t gsi_base; /* first global system interrupt it serves */
};

/* ISA IRQ `source` arrives on `gsi`; `flags` are MPS INTI flags
 * (bits 0-1 polarity, bits 2-3 trigger mode; 0 means the bus default). */
struct madt_override {
    uint8_t source;
    uint32_t gsi;
    uint16_t flags;
};

struct madt_info {
    uint64_t lapic_address; /* physical; a 64-bit override wins */
    uint32_t flags;
    size_t cpu_count; /* entries kept; past the limit, counted in dropped */
    struct madt_cpu cpus[MADT_MAX_CPUS];
    size_t ioapic_count;
    struct madt_ioapic ioapics[MADT_MAX_IOAPICS];
    size_t override_count;
    struct madt_override overrides[MADT_MAX_OVERRIDES];
    size_t dropped; /* CPUs, I/O APICs or overrides past the limits above */
};

/* Parse the whole table (header included, `length` bytes as read).
 * False, with *out unspecified, if it is not a sound MADT. */
bool madt_parse(const uint8_t *table, size_t length, struct madt_info *out);

/* The GSI for ISA IRQ `irq`, and its flags: an override's, or the same
 * number with flags 0 (edge, active high) if none. */
uint32_t madt_irq_to_gsi(const struct madt_info *info, uint8_t irq, uint16_t *flags);

#endif /* AUREON_LIB_MADT_H */
