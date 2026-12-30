/*
 * arch/x86_64/cpu.h - Basic CPU control.
 */
#ifndef AUREON_ARCH_X86_64_CPU_H
#define AUREON_ARCH_X86_64_CPU_H

#include <stdbool.h>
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

/* CR3 holds the physical address of the active PML4 (bits 51-12). */
static inline uint64_t cpu_read_cr3(void)
{
    uint64_t value;
    __asm__ volatile("mov %%cr3, %0" : "=r"(value));
    return value;
}

/*
 * Switch to another set of page tables. This also flushes every non-global
 * TLB entry. The "memory" clobber keeps the compiler from moving memory
 * accesses across the switch.
 */
static inline void cpu_write_cr3(uint64_t value)
{
    __asm__ volatile("mov %0, %%cr3" : : "r"(value) : "memory");
}

/* CR4: feature switches, such as SMEP (bit 20) and SMAP (bit 21). */
#define CPU_CR4_UMIP       (1ull << 11) /* SGDT, SIDT, SLDT, SMSW, STR fault in ring 3 */
#define CPU_CR4_SMEP       (1ull << 20)
#define CPU_CR4_SMAP       (1ull << 21)
#define CPU_CR4_OSFXSR     (1ull << 9)  /* FXSAVE/FXRSTOR and SSE allowed */
#define CPU_CR4_OSXMMEXCPT (1ull << 10) /* unmasked SSE exceptions raise #XM */
#define CPU_CR0_MP         (1ull << 1)  /* WAIT/FWAIT honour TS */
#define CPU_CR0_EM         (1ull << 2)  /* x87 emulation: every FPU instruction faults */
#define CPU_CR0_TS         (1ull << 3)  /* task switched: the next FPU use faults */
#define CPU_CR0_NE         (1ull << 5)  /* x87 errors as #MF, not the old IRQ 13 */

/* With SMAP on, RFLAGS.AC lets ring 0 reach user pages: STAC sets it, CLAC
 * clears it. Both are invalid instructions on a processor without SMAP. */
static inline void cpu_stac(void)
{
    __asm__ volatile("stac" : : : "memory");
}

static inline void cpu_clac(void)
{
    __asm__ volatile("clac" : : : "memory");
}

static inline uint64_t cpu_read_cr4(void)
{
    uint64_t value;
    __asm__ volatile("mov %%cr4, %0" : "=r"(value));
    return value;
}

static inline void cpu_write_cr4(uint64_t value)
{
    __asm__ volatile("mov %0, %%cr4" : : "r"(value) : "memory");
}

static inline uint64_t cpu_read_cr0(void)
{
    uint64_t value;
    __asm__ volatile("mov %%cr0, %0" : "=r"(value));
    return value;
}

static inline void cpu_write_cr0(uint64_t value)
{
    __asm__ volatile("mov %0, %%cr0" : : "r"(value) : "memory");
}

/* Drop the TLB entry for the page containing `virtual_address`, so the next
 * access re-reads the page tables. */
static inline void cpu_invlpg(uint64_t virtual_address)
{
    __asm__ volatile("invlpg (%0)" : : "r"(virtual_address) : "memory");
}

/*
 * Continue execution on another stack: load `stack_top` into RSP and call
 * `entry`, which must never return. RBP is cleared so stack traces end
 * there. `stack_top` must be 16-byte aligned (the System V ABI wants RSP
 * aligned at the CALL).
 */
__attribute__((noreturn)) static inline void cpu_switch_stack(uint64_t stack_top,
                                                              void (*entry)(void))
{
    __asm__ volatile("mov %0, %%rsp\n\t"
                     "xor %%ebp, %%ebp\n\t"
                     "call *%1\n\t"
                     "ud2"
                     :
                     : "r"(stack_top), "r"(entry)
                     : "memory");
    __builtin_unreachable();
}

static inline uint64_t cpu_read_rsp(void)
{
    uint64_t value;
    __asm__ volatile("mov %%rsp, %0" : "=r"(value));
    return value;
}

/* Model-specific register numbers. */
#define CPU_MSR_EFER 0xc0000080u
#define CPU_EFER_NXE (1ull << 11) /* no-execute page protection enabled */

static inline uint64_t cpu_read_msr(uint32_t msr)
{
    uint32_t low;
    uint32_t high;
    __asm__ volatile("rdmsr" : "=a"(low), "=d"(high) : "c"(msr));
    return ((uint64_t)high << 32) | low;
}

/* Read the selector currently in the task register (STR). */
static inline uint16_t cpu_read_task_register(void)
{
    uint16_t selector;
    __asm__ volatile("str %0" : "=r"(selector));
    return selector;
}

/* Allow maskable interrupts (STI). */
static inline void cpu_enable_interrupts(void)
{
    __asm__ volatile("sti" : : : "memory");
}

/* Mask maskable interrupts (CLI). */
static inline void cpu_disable_interrupts(void)
{
    __asm__ volatile("cli" : : : "memory");
}

/*
 * Enable interrupts and sleep until the next one, without a gap in which an
 * interrupt could slip by unnoticed. STI takes effect only after the next
 * instruction, so nothing can arrive between STI and HLT: an interrupt that
 * is already pending wakes the HLT at once. Call with interrupts disabled,
 * after checking there is nothing to do; returns with interrupts enabled.
 */
static inline void cpu_enable_interrupts_and_wait(void)
{
    __asm__ volatile("sti; hlt" : : : "memory");
}

#define CPU_RFLAGS_IF (1ull << 9) /* maskable interrupts enabled */

static inline uint64_t cpu_read_rflags(void)
{
    uint64_t value;
    __asm__ volatile("pushfq\n\t"
                     "pop %0"
                     : "=r"(value));
    return value;
}

/* Disable interrupts, returning whether they were enabled, for
 * cpu_interrupts_restore(): the two bracket a section that nothing may
 * interrupt, such as one another thread could otherwise enter midway. */
static inline bool cpu_interrupts_save(void)
{
    const bool enabled = (cpu_read_rflags() & CPU_RFLAGS_IF) != 0;
    cpu_disable_interrupts();
    return enabled;
}

static inline void cpu_interrupts_restore(bool enabled)
{
    if (enabled) {
        cpu_enable_interrupts();
    }
}

/* The time-stamp counter: counts at a constant rate since reset. */
static inline uint64_t cpu_read_tsc(void)
{
    uint32_t low;
    uint32_t high;
    __asm__ volatile("rdtsc" : "=a"(low), "=d"(high));
    return ((uint64_t)high << 32) | low;
}

/* Hint to the CPU that this is a spin-wait loop. */
static inline void cpu_pause(void)
{
    __asm__ volatile("pause" : : : "memory");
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
