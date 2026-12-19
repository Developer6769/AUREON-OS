/*
 * arch/x86_64/tss.h - The 64-bit Task State Segment.
 *
 * In 64-bit mode the TSS no longer switches tasks. It is a table of stack
 * pointers the CPU loads when an interrupt or exception arrives:
 *
 *   RSP0-2  Stack for a privilege change into ring 0-2. RSP0 is the kernel
 *           stack used when an interrupt interrupts user code (Milestone
 *           0.8). Unused, and left 0, while only kernel code runs.
 *   IST1-7  Interrupt Stack Table: an IDT entry may name one of these, and
 *           the CPU then *always* switches to that stack, whatever the state
 *           of the current one.
 *
 * The IST matters for exceptions that can happen *because* the current stack
 * is unusable. A double fault caused by a kernel stack overflow would
 * otherwise push its frame onto the same broken stack, fault again, and
 * reset the machine (a triple fault) without reporting anything.
 *
 * Reference: Intel SDM Vol. 3A, section 8.7 "Task Management in 64-bit Mode".
 */
#ifndef AUREON_ARCH_X86_64_TSS_H
#define AUREON_ARCH_X86_64_TSS_H

#include <stdint.h>

/*
 * IST slots, numbered as in the IDT gate's 3-bit IST field (1-7; 0 means "no
 * stack switch"). Each of these exceptions can occur while the current stack
 * is corrupt or in an unknown state:
 *   double fault   - often the result of a stack overflow;
 *   NMI            - can arrive at any instruction, even mid stack switch;
 *   machine check  - hardware error; the interrupted state is not trusted.
 */
enum tss_ist {
    TSS_IST_DOUBLE_FAULT = 1,
    TSS_IST_NMI = 2,
    TSS_IST_MACHINE_CHECK = 3,
};

#define TSS_IST_STACK_COUNT 3
#define TSS_IST_STACK_SIZE  (16u * 1024u)

/*
 * Fill in the TSS (IST stacks, no I/O permission bitmap), install its
 * descriptor in the GDT and load the task register. Requires gdt_init() to
 * have run. Must run once, with interrupts disabled, on the boot CPU.
 */
void tss_init(void);

/* The TSS of application processor `cpu` (1 to SMP_CPU_MAX - 1): its
 * stacks, its GDT descriptor, and the task register, on that CPU. */
void tss_init_cpu(unsigned int cpu, uint64_t kernel_stack_top,
                  const uint64_t ist_tops[TSS_IST_STACK_COUNT]);

/*
 * Point IST slot `slot` (1-TSS_IST_STACK_COUNT) at a new stack whose top is
 * `stack_top`. The CPU reads the TSS on every exception that uses the slot,
 * so this takes effect at once; the task register need not be reloaded.
 * Panics on a slot out of range or a top that is not 16-byte aligned.
 */
void tss_set_ist_stack(unsigned int slot, uint64_t stack_top);

/* The current top of IST slot `slot`, or 0 for a slot out of range. */
uint64_t tss_ist_stack(unsigned int slot);

/* The stack (RSP0) the CPU switches to when an interrupt or system call
 * arrives in ring 3: the running thread's kernel stack. */
void tss_set_kernel_stack(uint64_t stack_top);

#endif /* AUREON_ARCH_X86_64_TSS_H */
