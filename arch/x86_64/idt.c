/*
 * arch/x86_64/idt.c - The Interrupt Descriptor Table. See idt.h.
 */
#include "arch/x86_64/idt.h"
#include "kernel/panic.h"

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/gdt.h"
#include "arch/x86_64/idt_descriptor.h"
#include "arch/x86_64/tss.h"

#include <stdint.h>

/* Exception vectors that run on a dedicated IST stack (see tss.h). */
#define VECTOR_NMI           2
#define VECTOR_DOUBLE_FAULT  8
#define VECTOR_MACHINE_CHECK 18

/* Addresses of the per-vector entry stubs, defined in isr_stubs.asm. */
extern const uint64_t isr_stub_table[IDT_STUB_COUNT], isr_stub_table_end[];
void isr_stub_128(void);
void lapic_spurious_stub(void);

_Static_assert(sizeof(struct idt_gate_descriptor) == 16, "an IDT gate is 16 bytes");

/* Entries left zero are non-present gates. */
static struct idt_gate_descriptor idt[IDT_VECTOR_COUNT] __attribute__((aligned(16)));

static uint8_t ist_for_vector(unsigned int vector)
{
    switch (vector) {
    case VECTOR_NMI:
        return TSS_IST_NMI;
    case VECTOR_DOUBLE_FAULT:
        return TSS_IST_DOUBLE_FAULT;
    case VECTOR_MACHINE_CHECK:
        return TSS_IST_MACHINE_CHECK;
    default:
        return IDT_GATE_IST_NONE;
    }
}

void idt_init(void)
{
    if (isr_stub_table_end - isr_stub_table != IDT_STUB_COUNT) {
        panic("isr_stubs.asm does not have IDT_STUB_COUNT stubs");
    }
    /*
     * Interrupt gates (not trap gates) for all exceptions and IRQs: they clear
     * IF on entry, so no maskable interrupt can run on top of a half-handled
     * fault or interrupt.
     * DPL 0: user code (later) may not raise these vectors with INT n.
     */
    for (unsigned int vector = 0; vector < IDT_STUB_COUNT; vector++) {
        idt[vector] =
            idt_make_gate(isr_stub_table[vector], GDT_KERNEL_CODE_SELECTOR, ist_for_vector(vector),
                          IDT_GATE_TYPE_INTERRUPT, IDT_GATE_DPL_KERNEL);
    }

    /* The system call gate is the one vector ring 3 may raise with INT n.
     * An interrupt gate too: the kernel decides when to allow interrupts. */
    idt[IDT_SYSCALL_VECTOR] =
        idt_make_gate((uint64_t)(uintptr_t)isr_stub_128, GDT_KERNEL_CODE_SELECTOR,
                      IDT_GATE_IST_NONE, IDT_GATE_TYPE_INTERRUPT, IDT_GATE_DPL_USER);

    /* The LAPIC's spurious vector: a bare IRETQ. */
    idt[IDT_LAPIC_SPURIOUS_VECTOR] =
        idt_make_gate((uint64_t)(uintptr_t)lapic_spurious_stub, GDT_KERNEL_CODE_SELECTOR,
                      IDT_GATE_IST_NONE, IDT_GATE_TYPE_INTERRUPT, IDT_GATE_DPL_KERNEL);

    idt_load_this_cpu();
}

void idt_load_this_cpu(void)
{
    const struct cpu_descriptor_table_pointer pointer = {
        .limit = (uint16_t)(sizeof idt - 1),
        .base = (uint64_t)(uintptr_t)idt,
    };
    cpu_load_idt(&pointer);
}

bool idt_is_loaded(void)
{
    const struct cpu_descriptor_table_pointer current = cpu_read_idt();

    return current.base == (uint64_t)(uintptr_t)idt && current.limit == sizeof idt - 1;
}
