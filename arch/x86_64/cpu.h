/*
 * arch/x86_64/cpu.h - Basic CPU control.
 */
#ifndef AUREON_ARCH_X86_64_CPU_H
#define AUREON_ARCH_X86_64_CPU_H

#include <stdint.h>

/*
 * Read the selector currently loaded in a segment register. Used to verify
 * that the kernel's GDT is in effect.
 */
#define CPU_DEFINE_SEGMENT_READER(reg)                                                             \
    static inline uint16_t cpu_read_##reg(void)                                                    \
    {                                                                                              \
        uint16_t selector;                                                                         \
        __asm__ volatile("mov %%" #reg ", %0" : "=r"(selector));                                   \
        return selector;                                                                           \
    }

CPU_DEFINE_SEGMENT_READER(cs)
CPU_DEFINE_SEGMENT_READER(ds)
CPU_DEFINE_SEGMENT_READER(es)
CPU_DEFINE_SEGMENT_READER(fs)
CPU_DEFINE_SEGMENT_READER(gs)
CPU_DEFINE_SEGMENT_READER(ss)

#undef CPU_DEFINE_SEGMENT_READER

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
