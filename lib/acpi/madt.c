/*
 * lib/acpi/madt.c - The ACPI MADT. See madt.h.
 */
#include "lib/acpi/madt.h"

#define HEADER_LENGTH 44 /* the ACPI header (36), LAPIC address, flags */

static uint64_t le(const uint8_t *p, unsigned int n)
{
    uint64_t v = 0;
    for (unsigned int i = 0; i < n; i++) {
        v |= (uint64_t)p[i] << (8 * i);
    }
    return v;
}

static void add_cpu(struct madt_info *out, uint32_t apic_id, uint32_t uid, uint32_t flags)
{
    if (out->cpu_count == MADT_MAX_CPUS) {
        out->dropped++;
        return;
    }
    struct madt_cpu *cpu = &out->cpus[out->cpu_count++];
    cpu->apic_id = apic_id;
    cpu->processor_uid = uid;
    cpu->enabled = (flags & 1u) != 0;
    cpu->online_capable = (flags & 2u) != 0;
}

bool madt_parse(const uint8_t *table, size_t length, struct madt_info *out)
{
    if (table == NULL || out == NULL || length < HEADER_LENGTH) {
        return false;
    }
    if (table[0] != 'A' || table[1] != 'P' || table[2] != 'I' || table[3] != 'C') {
        return false;
    }
    const uint64_t declared = le(table + 4, 4);
    if (declared < HEADER_LENGTH || declared > length) {
        return false;
    }
    uint8_t sum = 0;
    for (size_t i = 0; i < declared; i++) {
        sum = (uint8_t)(sum + table[i]);
    }
    if (sum != 0) {
        return false;
    }
    *out = (struct madt_info){0};
    out->lapic_address = le(table + 36, 4);
    out->flags = (uint32_t)le(table + 40, 4);
    for (size_t at = HEADER_LENGTH; at < declared;) {
        if (declared - at < 2) {
            return false;
        }
        const uint8_t type = table[at];
        const uint8_t size = table[at + 1];
        if (size < 2 || size > declared - at) {
            return false; /* a zero length would loop forever */
        }
        const uint8_t *e = table + at;
        switch (type) {
        case 0: /* processor local APIC */
            if (size < 8) {
                return false;
            }
            add_cpu(out, e[3], e[2], (uint32_t)le(e + 4, 4));
            break;
        case 1: /* I/O APIC */
            if (size < 12) {
                return false;
            }
            if (out->ioapic_count == MADT_MAX_IOAPICS) {
                out->dropped++;
            } else {
                struct madt_ioapic *io = &out->ioapics[out->ioapic_count++];
                io->id = e[2];
                io->address = (uint32_t)le(e + 4, 4);
                io->gsi_base = (uint32_t)le(e + 8, 4);
            }
            break;
        case 2: /* interrupt source override */
            if (size < 10) {
                return false;
            }
            if (out->override_count == MADT_MAX_OVERRIDES) {
                out->dropped++;
            } else {
                struct madt_override *o = &out->overrides[out->override_count++];
                o->source = e[3];
                o->gsi = (uint32_t)le(e + 4, 4);
                o->flags = (uint16_t)le(e + 8, 2);
            }
            break;
        case 5: /* 64-bit local APIC address */
            if (size < 12) {
                return false;
            }
            out->lapic_address = le(e + 4, 8);
            break;
        case 9: /* processor local x2APIC */
            if (size < 16) {
                return false;
            }
            add_cpu(out, (uint32_t)le(e + 4, 4), (uint32_t)le(e + 12, 4), (uint32_t)le(e + 8, 4));
            break;
        default: /* NMI sources, local APIC NMIs, ...: not used yet */
            break;
        }
        at += size;
    }
    return true;
}

uint32_t madt_irq_to_gsi(const struct madt_info *info, uint8_t irq, uint16_t *flags)
{
    for (size_t i = 0; i < info->override_count; i++) {
        if (info->overrides[i].source == irq) {
            *flags = info->overrides[i].flags;
            return info->overrides[i].gsi;
        }
    }
    *flags = 0;
    return irq;
}
