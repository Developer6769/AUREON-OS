/*
 * arch/x86_64/irq.c - Hardware interrupt (IRQ) handlers. See irq.h.
 */
#include "arch/x86_64/irq.h"

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/idt.h"
#include "arch/x86_64/ioapic.h"
#include "arch/x86_64/lapic.h"
#include "arch/x86_64/pic.h"
#include "drivers/input/i8042.h"
#include "kernel/panic.h"
#include "kernel/process/process.h"
#include "kernel/sched/sched.h"
#include "kernel/ui/console.h"
#include "lib/format.h"

#include <stddef.h>
#include <stdint.h>

_Static_assert(IDT_IRQ_BASE == PIC_MASTER_VECTOR, "the IRQ gates are where the PIC delivers");
_Static_assert(IDT_IRQ_LAPIC_TIMER == PIC_IRQ_COUNT, "the ISA IRQs, then the LAPIC's");
_Static_assert(IDT_IRQ_COUNT == 23, "the boot log in kernel/main.c counts 23 IRQ gates");

static irq_handler_fn handlers[IDT_IRQ_COUNT];

/* True once the I/O APIC delivers the IRQs: then they end at the LAPIC. */
static bool ioapic_in_use;

static volatile uint64_t spurious_count = 0;

uint64_t irq_spurious_count(void)
{
    return spurious_count;
}

void irq_register(unsigned int irq, irq_handler_fn handler)
{
    if (irq >= IDT_IRQ_COUNT || handler == NULL) {
        panic("irq_register: invalid IRQ or handler");
    }
    if (handlers[irq] != NULL) {
        panic("irq_register: IRQ already has a handler");
    }
    handlers[irq] = handler;
    if (irq >= PIC_IRQ_COUNT) {
        return; /* from the LAPIC: unmasked where it is started */
    }
    if (!ioapic_in_use) {
        pic_unmask(irq);
    } else if (!ioapic_unmask_irq(irq)) {
        panic("irq_register: no I/O APIC pin for the IRQ");
    }
}

void irq_mask(unsigned int irq)
{
    if (irq >= PIC_IRQ_COUNT) {
        return;
    }
    if (ioapic_in_use) {
        ioapic_mask_irq(irq);
    } else {
        pic_mask(irq);
    }
}

bool irq_use_ioapic(const struct madt_info *madt)
{
    if (!ioapic_init(madt)) {
        return false;
    }
    const bool enabled = cpu_interrupts_save();
    for (unsigned int irq = 0; irq < PIC_IRQ_COUNT; irq++) {
        if (handlers[irq] != NULL && !ioapic_unmask_irq(irq)) {
            for (unsigned int i = 0; i < PIC_IRQ_COUNT; i++) {
                ioapic_mask_irq(i);
            }
            cpu_interrupts_restore(enabled);
            return false;
        }
    }
    for (unsigned int irq = 0; irq < PIC_IRQ_COUNT; irq++) {
        pic_mask(irq);
    }
    lapic_mask_lint0();
    ioapic_in_use = true;
    /* A byte the i8042 raised its line for before the switch would keep
     * the line high, and the I/O APIC, edge-triggered, would never see an
     * edge again: read whatever is waiting now. */
    static const unsigned int edge_devices[] = {I8042_KEYBOARD_IRQ, I8042_MOUSE_IRQ};
    for (size_t i = 0; i < sizeof edge_devices / sizeof edge_devices[0]; i++) {
        if (handlers[edge_devices[i]] != NULL) {
            handlers[edge_devices[i]](NULL); /* they do not read the frame */
        }
    }
    cpu_interrupts_restore(enabled);
    return true;
}

static void report_unexpected(const struct interrupt_frame *frame, unsigned int irq)
{
    char hex[FORMAT_HEX_U64_BUFFER_SIZE];

    format_hex_u64(hex, sizeof hex, irq, 2);
    console_write("\n[irq] unexpected IRQ ");
    console_write(hex);
    format_hex_u64(hex, sizeof hex, frame->vector, 2);
    console_write(" (vector ");
    console_write(hex);
    format_hex_u64(hex, sizeof hex, frame->rip, 16);
    console_write(") at rip=");
    console_write(hex);
    console_write("\n");
}

void irq_dispatch(struct interrupt_frame *frame)
{
    const unsigned int irq = (unsigned int)(frame->vector - IDT_IRQ_BASE);

    if (pic_handle_spurious(irq)) {
        spurious_count++;
        return;
    }
    if (handlers[irq] == NULL) {
        report_unexpected(frame, irq);
        panic("unhandled IRQ");
    }
    handlers[irq](frame);
    if (ioapic_in_use || irq >= PIC_IRQ_COUNT) {
        lapic_end_of_interrupt();
    } else {
        pic_end_of_interrupt(irq);
    }
    /* After the end of interrupt: another thread may run before this one
     * returns from the interrupt. */
    sched_irq_exit();
    /* A user program asked to end goes now, holding nothing. */
    if ((frame->cs & 3) == 3 && sched_exit_requested()) {
        process_end_requested();
    }
}
