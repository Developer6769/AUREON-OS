/*
 * arch/x86_64/ioapic.h - The I/O APIC: device interrupts to the local APIC.
 *
 * The I/O APICs that the MADT lists (lib/acpi/madt.h) take over from the legacy
 * PICs. Each has a redirection table, one entry per input pin (global
 * system interrupt, GSI); an entry names the vector, the destination LAPIC,
 * the trigger mode and polarity, and a mask bit. ISA IRQ n arrives on GSI n
 * unless the MADT overrides it (QEMU: IRQ 0, the PIT, on GSI 2), and is
 * delivered on the same vector as through the PICs, 0x20 + n, so the rest
 * of the kernel sees no difference.
 *
 * Reference: Intel 82093AA I/O APIC datasheet.
 */
#ifndef AUREON_ARCH_X86_64_IOAPIC_H
#define AUREON_ARCH_X86_64_IOAPIC_H

#include <stdbool.h>
#include <stdint.h>

struct madt_info;

/* Map every I/O APIC in `madt` and mask all their pins. False if there is
 * none, or one's registers cross a page: then the PICs stay in use. */
bool ioapic_init(const struct madt_info *madt);

/* Route ISA IRQ `irq` (0-15) to vector 0x20 + irq on this CPU, unmasked,
 * or mask it. False if no I/O APIC serves its GSI. */
bool ioapic_unmask_irq(unsigned int irq);
void ioapic_mask_irq(unsigned int irq);

#endif /* AUREON_ARCH_X86_64_IOAPIC_H */
