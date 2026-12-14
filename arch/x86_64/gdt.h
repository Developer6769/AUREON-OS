/*
 * arch/x86_64/gdt.h - The kernel's Global Descriptor Table.
 *
 * Limine enters the kernel with its own GDT, which lives in
 * bootloader-reclaimable memory. Before that memory can be reused, the kernel
 * must install a GDT it owns. Even though 64-bit mode ignores segment base and
 * limit, the GDT still defines the privilege level of code (ring 0 kernel,
 * ring 3 user), and will hold the TSS descriptor needed for interrupt stacks.
 *
 * Layout (selector = index * 8, low two bits = requested privilege level):
 *
 *   index  selector  segment
 *   0      0x00      null (required by the CPU)
 *   1      0x08      kernel code, 64-bit, ring 0
 *   2      0x10      kernel data, ring 0
 *   3      0x1B      user data, ring 3     (0x18 | RPL 3)
 *   4      0x23      user code, 64-bit, ring 3 (0x20 | RPL 3)
 *
 * The order is deliberate, including user data before user code: the
 * SYSCALL/SYSRET instructions (Milestone 0.8) derive the selectors from fixed
 * offsets, requiring kernel code, kernel data, user data, user code in that
 * order. Fixing it now means selectors never have to be renumbered.
 */
#ifndef AUREON_ARCH_X86_64_GDT_H
#define AUREON_ARCH_X86_64_GDT_H

#include <stdint.h>

#define GDT_SELECTOR_RPL_USER 0x3

#define GDT_KERNEL_CODE_SELECTOR 0x08
#define GDT_KERNEL_DATA_SELECTOR 0x10
#define GDT_USER_DATA_SELECTOR   (0x18 | GDT_SELECTOR_RPL_USER)
#define GDT_USER_CODE_SELECTOR   (0x20 | GDT_SELECTOR_RPL_USER)

/*
 * Build the GDT, load it with LGDT, and reload every segment register so that
 * none still refers to the bootloader's table: CS through a far return, and
 * DS, ES, FS, GS, SS with the kernel data selector.
 *
 * Must run with interrupts disabled, on the boot CPU, before anything else
 * depends on segment selectors. Safe to call only once.
 */
void gdt_init(void);

#endif /* AUREON_ARCH_X86_64_GDT_H */
