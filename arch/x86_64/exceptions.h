/*
 * arch/x86_64/exceptions.h - CPU exception reporting.
 *
 * interrupt_dispatch() (declared in interrupt_frame.h) receives every
 * exception and interrupt. Policy for now:
 *
 *   - #BP (breakpoint, from INT3) is counted and returns: the interrupted code
 *     continues at the next instruction. The boot self-test relies on this.
 *   - Every other exception is unexpected: its name, error code, faulting
 *     address and all registers are printed, then the kernel panics.
 *   - Vectors 0x20-0x2f are hardware interrupts, passed to irq_dispatch().
 */
#ifndef AUREON_ARCH_X86_64_EXCEPTIONS_H
#define AUREON_ARCH_X86_64_EXCEPTIONS_H

#include <stdint.h>

#define EXCEPTION_VECTOR_NMI           2
#define EXCEPTION_VECTOR_BREAKPOINT    3
#define EXCEPTION_VECTOR_DOUBLE_FAULT  8
#define EXCEPTION_VECTOR_PAGE_FAULT    14
#define EXCEPTION_VECTOR_MACHINE_CHECK 18

/* Number of breakpoint exceptions handled since boot. */
uint64_t exceptions_breakpoint_count(void);

#endif /* AUREON_ARCH_X86_64_EXCEPTIONS_H */
