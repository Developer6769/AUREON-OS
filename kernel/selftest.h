/*
 * kernel/selftest.h - Boot-time fault injection for testing.
 *
 * The exception handlers can only be tested by causing exceptions. Booting
 * with `selftest=<case>` on the kernel command line makes the kernel trigger
 * that fault on purpose after early initialization; the QEMU test suite
 * (`make test-faults`) then checks that the fault is reported correctly.
 * Without the option, nothing happens.
 *
 * CPU fault cases (each must end in an exception report and a kernel panic):
 *
 *   fault-de  divide by zero                       -> #DE, vector 0x00
 *   fault-ud  undefined instruction (UD2)          -> #UD, vector 0x06
 *   fault-gp  access to a non-canonical address    -> #GP, vector 0x0d
 *   fault-pf  read of an unmapped address          -> #PF, vector 0x0e
 *   fault-df  exception with an unusable stack     -> #DF, vector 0x08,
 *             which can only be reported because the double fault gate
 *             switches to its own IST stack
 *
 * Kernel check cases (each must end in a kernel panic with a specific reason):
 *
 *   pmm-double-free  free the same physical page twice -> pmm_free_page panics
 *
 * Page protection cases (each must end in a page fault: the CPU, not just
 * the page table bits, enforces W^X on the kernel's own mappings):
 *
 *   vmm-write-text  write to the first byte of kernel code -> #PF, error 0x3
 *                   (present, write), cr2 = the start of .text
 *   vmm-exec-data   jump to the first byte of kernel data -> #PF, error 0x11
 *                   (present, instruction fetch), cr2 = the start of .data
 *
 *   kernel-stack-overflow  push until the kernel stack runs into its guard
 *                   page -> the #PF cannot be delivered on that stack, so it
 *                   becomes #DF, vector 0x08, reported on the IST1 stack with
 *                   rsp = the bottom of the kernel stack
 *
 *   ist-stack-overflow  push until the double fault (IST1) stack runs into
 *                   its guard page -> #DF, reported on a fresh IST1 stack
 *                   (the CPU always reloads it from the top), with rsp =
 *                   the bottom of the IST1 stack, 0xffffe00000021000
 *
 *   vmm-alloc-guard  write 8 bytes below a vmm_alloc_pages() allocation, into
 *                   its guard page -> #PF, error 0x2 (not present, write),
 *                   cr2 = 0xffffd00000011ff8 (the allocation is at
 *                   0xffffd00000012000, after the heap's 64 KiB chunk)
 *   vmm-bad-free    free a 2-page allocation as 1 page -> vmm_free_pages
 *                   panics before changing anything
 *
 *   heap-double-free  kfree the same block twice -> kfree panics
 *   heap-bad-free     kfree a stack address -> kfree panics
 *   heap-overflow     write 40 bytes into a 32-byte block, over the header
 *                     of the block after it, then kfree that block -> kfree
 *                     panics on the corrupted header
 *
 * Interrupt cases:
 *
 *   irq-unhandled  raise IRQ 3's vector (0x23) with INT, with no handler
 *                  registered -> irq_dispatch() reports it and panics
 *
 * Console case:
 *
 *   fb-fault       point the framebuffer at an unmapped address, then print
 *                  -> #PF, error 0x2, while drawing; the report faults again
 *                  while drawing, and the report of that fault goes to
 *                  serial only, followed by the panic
 */
#ifndef AUREON_KERNEL_SELFTEST_H
#define AUREON_KERNEL_SELFTEST_H

/*
 * Run the fault named by the `selftest` command line option, if any. Returns
 * only when no self-test was requested. An unknown case name panics, so a
 * typo in a test configuration cannot silently pass as a normal boot.
 */
void selftest_run_requested(const char *cmdline);

#endif /* AUREON_KERNEL_SELFTEST_H */
