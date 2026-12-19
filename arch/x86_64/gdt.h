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
 *   5-6    0x28      TSS (a 16-byte system descriptor, two slots)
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
#define GDT_TSS_SELECTOR         0x28

/*
 * Build the GDT, load it with LGDT, and reload every segment register so that
 * none still refers to the bootloader's table: CS through a far return, and
 * DS, ES, FS, GS, SS with the kernel data selector.
 *
 * Must run with interrupts disabled, on the boot CPU, before anything else
 * depends on segment selectors. Safe to call only once.
 */
void gdt_init(void);

/*
 * Write the descriptor for a TSS at `base`, `limit` + 1 bytes long, into the
 * TSS slots. The descriptor is marked available; loading it into the task
 * register (LTR with GDT_TSS_SELECTOR) is the caller's job. Call after
 * gdt_init(), once.
 */
void gdt_install_tss(uint64_t base, uint32_t limit);

/* Load the (shared) GDT on this CPU and reload the segment registers: for
 * an application processor coming from the bootloader's table. */
void gdt_load_this_cpu(void);

/* Write the TSS descriptor of CPU `cpu` (1 to SMP_CPU_MAX - 1; CPU 0 uses
 * gdt_install_tss) and return its selector, for LTR. */
uint16_t gdt_install_cpu_tss(unsigned int cpu, uint64_t base, uint32_t limit);

/*
 * The system type currently stored in the TSS descriptor:
 * GDT_SYSTEM_TYPE_TSS_AVAILABLE before LTR, GDT_SYSTEM_TYPE_TSS_BUSY after
 * the CPU has accepted it (see arch/x86_64/gdt_descriptor.h).
 */
uint8_t gdt_tss_descriptor_type(void);

#endif /* AUREON_ARCH_X86_64_GDT_H */
