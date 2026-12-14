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
 * Load the task register (LTR) with a TSS selector. The CPU reads the TSS
 * descriptor from the GDT, requires it to be an *available* TSS, and marks it
 * *busy* in the GDT. Raises #GP if the selector does not name a valid TSS.
 */
static inline void cpu_load_task_register(uint16_t selector)
{
    __asm__ volatile("ltr %0" : : "r"(selector) : "memory");
}

/*
 * Operand of LGDT/LIDT/SGDT/SIDT: table size in bytes minus one, then its
 * linear address.
 */
struct cpu_descriptor_table_pointer {
    uint16_t limit;
    uint64_t base;
} __attribute__((packed));

_Static_assert(sizeof(struct cpu_descriptor_table_pointer) == 10,
               "descriptor table pointer must be 10 bytes");

/* Load the interrupt descriptor table register (LIDT). */
static inline void cpu_load_idt(const struct cpu_descriptor_table_pointer *pointer)
{
    __asm__ volatile("lidt %0" : : "m"(*pointer) : "memory");
}

/* Read the interrupt descriptor table register (SIDT). */
static inline struct cpu_descriptor_table_pointer cpu_read_idt(void)
{
    struct cpu_descriptor_table_pointer pointer;
    __asm__ volatile("sidt %0" : "=m"(pointer));
    return pointer;
}

/* CR2 holds the linear address that caused the most recent page fault. */
static inline uint64_t cpu_read_cr2(void)
{
    uint64_t value;
    __asm__ volatile("mov %%cr2, %0" : "=r"(value));
    return value;
}

/* Read the selector currently in the task register (STR). */
static inline uint16_t cpu_read_task_register(void)
{
    uint16_t selector;
    __asm__ volatile("str %0" : "=r"(selector));
    return selector;
}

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
