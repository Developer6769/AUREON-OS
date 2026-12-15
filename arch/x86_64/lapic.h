/*
 * arch/x86_64/lapic.h - The local APIC, in virtual wire mode.
 *
 * Every x86_64 core has a local APIC (LAPIC), and every interrupt reaches the
 * core through it, including those of the legacy 8259 PICs: the master PIC's
 * output is wired to the LAPIC's LINT0 pin. The UEFI firmware leaves the
 * LAPIC enabled but with LINT0 masked, so PIC interrupts never arrive.
 *
 * lapic_init() sets up "virtual wire mode" (Intel MultiProcessor
 * Specification, section 3.6.2.2): LINT0 delivers ExtINT, which makes the
 * CPU fetch the vector from the PIC as if the LAPIC were not there, and
 * LINT1 delivers NMI. The LAPIC's own timer stays masked.
 *
 * Only xAPIC mode (registers in a 4 KiB MMIO page) is supported. The I/O
 * APIC and the LAPIC timer are left for later.
 *
 * Reference: Intel SDM Vol. 3A, chapter 12 "Advanced Programmable Interrupt
 * Controller (APIC)".
 */
#ifndef AUREON_ARCH_X86_64_LAPIC_H
#define AUREON_ARCH_X86_64_LAPIC_H

#include <stdint.h>

/*
 * Map the LAPIC's registers and set up virtual wire mode, then read the LVT
 * entries back. Needs the VMM. Panics if the LAPIC is disabled, in x2APIC
 * mode, or does not take the configuration.
 */
void lapic_init(void);

/* The physical and virtual address of the LAPIC registers (after init). */
uint64_t lapic_physical_base(void);
uint64_t lapic_virtual_base(void);

#endif /* AUREON_ARCH_X86_64_LAPIC_H */
