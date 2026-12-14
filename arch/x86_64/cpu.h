/*
 * arch/x86_64/cpu.h - Basic CPU control.
 */
#ifndef AUREON_ARCH_X86_64_CPU_H
#define AUREON_ARCH_X86_64_CPU_H

/*
 * Stop this CPU permanently.
 *
 * CLI masks maskable interrupts and HLT idles the core until the next interrupt.
 * The loop matters: a non-maskable interrupt (NMI) or system management
 * interrupt can still wake the CPU from HLT, and without the loop execution
 * would fall through into whatever follows.
 */
__attribute__((noreturn)) static inline void cpu_halt_forever(void)
{
    for (;;) {
        __asm__ volatile("cli; hlt" : : : "memory");
    }
}

#endif /* AUREON_ARCH_X86_64_CPU_H */
