/*
 * arch/x86_64/ioapic.c - The I/O APIC. See ioapic.h.
 */
#include "arch/x86_64/ioapic.h"

#include "arch/x86_64/idt.h"
#include "arch/x86_64/lapic.h"
#include "lib/acpi/madt.h"
#include "mm/vmm.h"

#include <stddef.h>

/* Registers are reached through an index (IOREGSEL) and a window (IOWIN). */
#define IOREGSEL 0x00
#define IOWIN    0x10

#define REG_VERSION     0x01 /* bits 16-23: the last redirection entry */
#define REG_REDIRECTION 0x10 /* entry n: registers 0x10 + 2n (low), + 1 (high) */
#define MAX_PINS        120  /* entries whose registers an 8-bit index reaches */
#define ISA_IRQS        16

#define ENTRY_MASKED     (1u << 16)
#define ENTRY_LEVEL      (1u << 15)
#define ENTRY_ACTIVE_LOW (1u << 13)

/* MPS INTI flags, from a MADT interrupt source override. */
#define INTI_POLARITY_MASK 0x3u
#define INTI_ACTIVE_LOW    0x3u
#define INTI_TRIGGER_MASK  0xcu
#define INTI_LEVEL         0xcu

static struct ioapic {
    volatile uint32_t *registers;
    uint32_t gsi_base;
    uint32_t pins;
} ioapics[MADT_MAX_IOAPICS];
static size_t ioapic_count;
static const struct madt_info *madt;

static uint32_t read_register(const struct ioapic *io, uint8_t index)
{
    io->registers[IOREGSEL / 4] = index;
    return io->registers[IOWIN / 4];
}

static void write_register(const struct ioapic *io, uint8_t index, uint32_t value)
{
    io->registers[IOREGSEL / 4] = index;
    io->registers[IOWIN / 4] = value;
}

bool ioapic_init(const struct madt_info *info)
{
    if (info == NULL || info->ioapic_count == 0) {
        return false;
    }
    for (size_t i = 0; i < info->ioapic_count; i++) {
        struct ioapic *io = &ioapics[i];
        /* The registers (0x20 bytes) may sit anywhere in a page. */
        const uint32_t address = info->ioapics[i].address;
        const uint32_t offset = address & 0xfffu;
        if (offset > 0x1000u - 0x20u) {
            return false;
        }
        const uint64_t page = vmm_map_mmio(address - offset, 1);
        io->registers = (volatile uint32_t *)(uintptr_t)(page + offset);
        io->gsi_base = info->ioapics[i].gsi_base;
        io->pins = ((read_register(io, REG_VERSION) >> 16) & 0xffu) + 1;
        if (io->pins > MAX_PINS) {
            io->pins = MAX_PINS; /* the 8-bit register index ends there */
        }
        for (uint32_t pin = 0; pin < io->pins; pin++) {
            write_register(io, (uint8_t)(REG_REDIRECTION + 2 * pin), ENTRY_MASKED);
            write_register(io, (uint8_t)(REG_REDIRECTION + 2 * pin + 1), 0);
        }
    }
    ioapic_count = info->ioapic_count;
    madt = info;
    return true;
}

/* The I/O APIC and pin that serve `gsi`, or NULL. */
static const struct ioapic *serving(uint32_t gsi, uint32_t *pin)
{
    for (size_t i = 0; i < ioapic_count; i++) {
        if (gsi >= ioapics[i].gsi_base && gsi - ioapics[i].gsi_base < ioapics[i].pins) {
            *pin = gsi - ioapics[i].gsi_base;
            return &ioapics[i];
        }
    }
    return NULL;
}

bool ioapic_unmask_irq(unsigned int irq)
{
    if (madt == NULL || irq >= ISA_IRQS) {
        return false;
    }
    uint16_t flags;
    const uint32_t gsi = madt_irq_to_gsi(madt, (uint8_t)irq, &flags);
    uint32_t pin;
    const struct ioapic *io = serving(gsi, &pin);
    if (io == NULL) {
        return false;
    }
    /* ISA defaults (flags 0): edge-triggered, active high. */
    uint32_t low = IDT_IRQ_BASE + irq;
    if ((flags & INTI_POLARITY_MASK) == INTI_ACTIVE_LOW) {
        low |= ENTRY_ACTIVE_LOW;
    }
    if ((flags & INTI_TRIGGER_MASK) == INTI_LEVEL) {
        low |= ENTRY_LEVEL;
    }
    /* High half first, with the entry still masked, then the low half. */
    write_register(io, (uint8_t)(REG_REDIRECTION + 2 * pin), ENTRY_MASKED);
    write_register(io, (uint8_t)(REG_REDIRECTION + 2 * pin + 1), (uint32_t)lapic_id() << 24);
    write_register(io, (uint8_t)(REG_REDIRECTION + 2 * pin), low);
    return true;
}

void ioapic_mask_irq(unsigned int irq)
{
    if (madt == NULL || irq >= ISA_IRQS) {
        return;
    }
    uint16_t flags;
    uint32_t pin;
    const struct ioapic *io = serving(madt_irq_to_gsi(madt, (uint8_t)irq, &flags), &pin);
    if (io != NULL) {
        write_register(io, (uint8_t)(REG_REDIRECTION + 2 * pin), ENTRY_MASKED);
    }
}
