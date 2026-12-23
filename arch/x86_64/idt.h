/*
 * arch/x86_64/idt.h - The Interrupt Descriptor Table.
 *
 * The IDT has one 16-byte gate per interrupt vector (256 in total) telling
 * the CPU which code to run, on which stack, at which privilege level.
 * Vectors 0-31 are reserved for CPU exceptions; 32-255 are for hardware and
 * software interrupts.
 *
 * Currently the 32 exception vectors and the 16 legacy PIC IRQ vectors
 * (0x20-0x2f, see pic.h) have gates. The others are left non-present:
 * delivering one raises a general protection fault, which is reported like
 * any other unexpected exception.
 */
#ifndef AUREON_ARCH_X86_64_IDT_H
#define AUREON_ARCH_X86_64_IDT_H

#include <stdbool.h>

#define IDT_VECTOR_COUNT          256
#define IDT_EXCEPTION_COUNT       32
#define IDT_IRQ_BASE              32 /* the first IRQ vector, PIC_MASTER_VECTOR */
#define IDT_IRQ_COUNT             23 /* ISA IRQs and those below */
#define IDT_IRQ_LAPIC_TIMER       16 /* vector 0x30, from this CPU's LAPIC */
#define IDT_IRQ_NIC               17 /* vector 0x31, the network card's MSI */
#define IDT_IRQ_DISK              18 /* vector 0x32, the AHCI controller's MSI */
#define IDT_IRQ_SMP               19 /* vector 0x33, CPUs signalling each other (smp.c) */
#define IDT_IRQ_IOMMU             20 /* vector 0x34, the IOMMU blocked an access */
#define IDT_IRQ_USB               21 /* vector 0x35, the USB controller's MSI */
#define IDT_IRQ_NVME              22 /* vector 0x36, the NVMe controller's MSI-X */
#define IDT_STUB_COUNT            (IDT_IRQ_BASE + IDT_IRQ_COUNT)
#define IDT_SYSCALL_VECTOR        0x80
#define IDT_LAPIC_SPURIOUS_VECTOR 0xff /* SPURIOUS_VECTOR in lapic.c */

/*
 * Fill in the exception and IRQ gates and load the IDT with LIDT. Requires
 * the GDT (for the kernel code selector) and the TSS (for the IST stacks used
 * by the double fault, NMI and machine check gates). Run once, interrupts
 * disabled.
 */
void idt_init(void);

/* Load the (shared) IDT on this CPU: for application processors. */
void idt_load_this_cpu(void);

/* True if the CPU's IDTR (read with SIDT) points at this IDT, full size. */
bool idt_is_loaded(void);

#endif /* AUREON_ARCH_X86_64_IDT_H */
