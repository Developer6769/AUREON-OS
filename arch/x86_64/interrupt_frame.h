/*
 * arch/x86_64/interrupt_frame.h - CPU state saved on interrupt entry.
 *
 * When an exception or interrupt arrives, the CPU pushes SS, RSP, RFLAGS, CS
 * and RIP (and, for some exceptions, an error code). The entry stub in
 * isr_stubs.asm then pushes a placeholder error code where the CPU did not
 * push one, the vector number, and all 15 general-purpose registers, and
 * passes a pointer to the result to interrupt_dispatch().
 *
 * The struct below must match that push order exactly, lowest address first
 * (the last value pushed). The static assertions pin the layout; the boot
 * self-test checks that registers survive a full round trip.
 */
#ifndef AUREON_ARCH_X86_64_INTERRUPT_FRAME_H
#define AUREON_ARCH_X86_64_INTERRUPT_FRAME_H

#include <stddef.h>
#include <stdint.h>

struct interrupt_frame {
    /* Pushed by isr_common, in reverse order of pushing. */
    uint64_t r15, r14, r13, r12, r11, r10, r9, r8;
    uint64_t rbp, rdi, rsi, rdx, rcx, rbx, rax;

    /* Pushed by the per-vector stub. */
    uint64_t vector;
    uint64_t error_code; /* 0 for exceptions that do not push one */

    /* Pushed by the CPU. */
    uint64_t rip;
    uint64_t cs;
    uint64_t rflags;
    uint64_t rsp;
    uint64_t ss;
};

_Static_assert(offsetof(struct interrupt_frame, rax) == 14 * 8, "15 saved GPRs, r15 lowest");
_Static_assert(offsetof(struct interrupt_frame, vector) == 15 * 8, "vector follows the GPRs");
_Static_assert(offsetof(struct interrupt_frame, rip) == 17 * 8, "CPU frame follows error code");
_Static_assert(sizeof(struct interrupt_frame) == 22 * 8, "22 eight-byte slots");

/*
 * The System V ABI requires RSP to be a multiple of 16 at a CALL. The CPU
 * aligns RSP to 16 before pushing its frame, so the stub keeps that alignment
 * only if the whole frame is a multiple of 16 bytes.
 */
_Static_assert(sizeof(struct interrupt_frame) % 16 == 0, "frame keeps the stack 16-aligned");

/*
 * Called from isr_common (isr_stubs.asm) with interrupts disabled. May modify
 * the frame; the stub restores registers from it and returns with IRETQ.
 */
void interrupt_dispatch(struct interrupt_frame *frame);

#endif /* AUREON_ARCH_X86_64_INTERRUPT_FRAME_H */
