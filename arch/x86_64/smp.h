/*
 * arch/x86_64/smp.h - The other CPUs: start-up, per-CPU data, IPIs and TLB
 * shootdowns.
 *
 * The bootloader (Limine's MP request) starts the application processors
 * (APs) and parks them; smp_start() hands each one a stack and sends it to
 * smp_ap_main(), which loads the kernel's page tables, GDT, its own TSS and
 * the IDT, sets up its LAPIC, and then idles with interrupts on. They run
 * work they are given with smp_run(): the boot self-test's stress of the
 * shared allocators, and then sched_run_this_cpu(), after which each AP
 * runs threads like the boot CPU (kernel/sched/sched.c). They answer TLB
 * shootdowns throughout.
 *
 * Per-CPU data is found by the LAPIC id, not by GS: the kernel's entry
 * paths do no SWAPGS, and a program can load GS itself, so a GS base could
 * not be trusted on entry from ring 3.
 */
#ifndef AUREON_ARCH_X86_64_SMP_H
#define AUREON_ARCH_X86_64_SMP_H

#include <stdbool.h>
#include <stdint.h>

/* CPUs the kernel uses, the boot CPU included. With more, the rest stay
 * parked by the bootloader and its memory is not reclaimed. */
#define SMP_CPU_MAX 16

struct smp_cpu {
    uint64_t stack_top; /* first: smp_entry.asm loads it */
    uint64_t ist_tops[3];
    uint32_t index;
    uint32_t lapic_id;
    volatile uint32_t online;
    volatile uint32_t tlb_pending; /* a shootdown waits for this CPU */
    void (*volatile work)(void *argument);
    void *volatile work_argument;
    volatile uint64_t ipis;       /* IPIs taken */
    volatile uint64_t user_calls; /* system calls from programs handled here */
};

extern struct smp_cpu smp_cpus[SMP_CPU_MAX];

struct limine_mp_response;

/*
 * Start the CPUs the bootloader reports (after lapic_init(), before the
 * bootloader's memory is reclaimed: the parked CPUs run from it). Logs how
 * many came up. Returns false if one did not leave the bootloader's memory,
 * which must then be kept.
 */
bool smp_start(const struct limine_mp_response *mp);

/* This CPU's index: 0 for the boot CPU, then 1, 2, ... */
unsigned int smp_cpu_index(void);

/* CPUs running the kernel. */
unsigned int smp_cpu_count(void);

/* Answer what other CPUs wait for (a TLB shootdown, a stop). Lock waits
 * call it, so a CPU spinning with interrupts off still answers. */
void smp_poll(void);

/* Drop the translation of kernel page `virtual_address` from every CPU's
 * TLB, and wait until they all have. */
void smp_tlb_flush(uint64_t virtual_address);

/* Halt the other CPUs (for panic). */
void smp_stop_others(void);

/* Run `work(argument)` on AP `cpu`, interrupts on; false if it is not
 * online or still busy. smp_wait() waits until it has returned. */
bool smp_run(unsigned int cpu, void (*work)(void *argument), void *argument);
void smp_wait(unsigned int cpu);

/* End CPU `cpu`'s halt (an IPI), so that it looks for a thread to run.
 * False if the IPI could not be sent. */
bool smp_wake(unsigned int cpu);

/* TLB shootdowns done so far. */
uint64_t smp_shootdown_count(void);

/* With more than one CPU: every CPU allocates and frees heap memory and
 * pages at once, and the APs check that a page remapped by the boot CPU
 * is seen remapped; logged. Panics on a failure. */
void smp_self_test(void);

#endif /* AUREON_ARCH_X86_64_SMP_H */
