/*
 * arch/x86_64/idt.h - The Interrupt Descriptor Table.
 *
 * The IDT has one 16-byte gate per interrupt vector (256 in total) telling
 * the CPU which code to run, on which stack, at which privilege level.
 * Vectors 0-31 are reserved for CPU exceptions; 32-255 are for hardware and
 * software interrupts.
 *
 * Currently only the 32 exception vectors have gates. The others are left
 * non-present: delivering one raises a general protection fault, which is
 * reported like any other unexpected exception.
 */
#ifndef AUREON_ARCH_X86_64_IDT_H
#define AUREON_ARCH_X86_64_IDT_H

#include <stdbool.h>

#define IDT_VECTOR_COUNT    256
#define IDT_EXCEPTION_COUNT 32

/*
 * Fill in the exception gates and load the IDT with LIDT. Requires the GDT
 * (for the kernel code selector) and the TSS (for the IST stacks used by the
 * double fault, NMI and machine check gates). Run once, interrupts disabled.
 */
void idt_init(void);

/* True if the CPU's IDTR (read with SIDT) points at this IDT, full size. */
bool idt_is_loaded(void);

#endif /* AUREON_ARCH_X86_64_IDT_H */
