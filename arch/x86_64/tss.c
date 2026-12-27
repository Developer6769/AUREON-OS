/*
 * arch/x86_64/tss.c - The 64-bit Task State Segment. See tss.h.
 */
#include "arch/x86_64/tss.h"

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/gdt.h"
#include "arch/x86_64/smp.h"
#include "kernel/panic.h"

#include <stddef.h>
#include <stdint.h>

/*
 * Hardware-defined layout (Intel SDM Vol. 3A, figure 8-11). Packed, because
 * the 64-bit fields start at offset 4 and are not naturally aligned.
 */
struct tss {
    uint32_t reserved0;
    uint64_t rsp[3]; /* RSP0-RSP2 */
    uint64_t reserved1;
    uint64_t ist[7]; /* IST1-IST7, stored at ist[0]-ist[6] */
    uint64_t reserved2;
    uint16_t reserved3;
    uint16_t iomap_base; /* offset of the I/O permission bitmap from the TSS base */
} __attribute__((packed));

_Static_assert(offsetof(struct tss, rsp) == 0x04, "RSP0 must be at offset 0x04");
_Static_assert(offsetof(struct tss, ist) == 0x24, "IST1 must be at offset 0x24");
_Static_assert(offsetof(struct tss, iomap_base) == 0x66, "I/O map base must be at offset 0x66");
_Static_assert(sizeof(struct tss) == 0x68, "a 64-bit TSS is 104 bytes");
_Static_assert(TSS_IST_MACHINE_CHECK == TSS_IST_STACK_COUNT, "one stack per IST slot in use");

/* 16-byte alignment: the CPU aligns RSP to 16 bytes on an interrupt anyway. */
#define STACK_ALIGNMENT 16

static struct tss tss __attribute__((aligned(16)));

/*
 * Early-boot IST stacks, statically allocated because tss_init() runs before
 * any memory allocator exists. They have no guard pages; once the kernel has
 * its own page tables, tss_set_ist_stack() replaces them with guarded
 * stacks (see docs/memory/VIRTUAL_MEMORY.md).
 */
static uint8_t ist_stacks[TSS_IST_STACK_COUNT][TSS_IST_STACK_SIZE]
    __attribute__((aligned(STACK_ALIGNMENT)));

void tss_init(void)
{
    /* Stacks grow downwards, so each IST entry is the address just past the
     * end of its stack. IST n is stored at ist[n - 1]. */
    for (unsigned int slot = 1; slot <= TSS_IST_STACK_COUNT; slot++) {
        uint8_t *stack = ist_stacks[slot - 1];
        tss.ist[slot - 1] = (uint64_t)(uintptr_t)(stack + TSS_IST_STACK_SIZE);
    }

    /* An I/O map base at or past the TSS limit means "no bitmap": user code
     * (ring 3, when it exists) gets no access to any I/O port. */
    tss.iomap_base = (uint16_t)sizeof tss;

    gdt_install_tss((uint64_t)(uintptr_t)&tss, (uint32_t)(sizeof tss - 1));
    cpu_load_task_register(GDT_TSS_SELECTOR);
}

/* The other CPUs' TSSs (index 0 unused: the boot CPU has `tss`). */
static struct tss cpu_tss[SMP_CPU_MAX] __attribute__((aligned(16)));

void tss_init_cpu(unsigned int cpu, uint64_t kernel_stack_top,
                  const uint64_t ist_tops[TSS_IST_STACK_COUNT])
{
    struct tss *t = &cpu_tss[cpu];
    t->rsp[0] = kernel_stack_top;
    for (unsigned int slot = 1; slot <= TSS_IST_STACK_COUNT; slot++) {
        t->ist[slot - 1] = ist_tops[slot - 1];
    }
    t->iomap_base = (uint16_t)sizeof *t;
    cpu_load_task_register(
        gdt_install_cpu_tss(cpu, (uint64_t)(uintptr_t)t, (uint32_t)(sizeof *t - 1)));
}

void tss_set_ist_stack(unsigned int slot, uint64_t stack_top)
{
    if (slot < 1 || slot > TSS_IST_STACK_COUNT || stack_top % STACK_ALIGNMENT != 0) {
        panic("tss_set_ist_stack: invalid IST slot or unaligned stack");
    }
    tss.ist[slot - 1] = stack_top;
}

void tss_set_kernel_stack(uint64_t stack_top)
{
    /* This CPU's TSS: interrupts are off, so the CPU cannot change. */
    const unsigned int cpu = smp_cpu_index();
    if (cpu == 0) {
        tss.rsp[0] = stack_top;
    } else {
        cpu_tss[cpu].rsp[0] = stack_top;
    }
}

uint64_t tss_ist_stack(unsigned int slot)
{
    if (slot < 1 || slot > TSS_IST_STACK_COUNT) {
        return 0;
    }
    return tss.ist[slot - 1];
}
