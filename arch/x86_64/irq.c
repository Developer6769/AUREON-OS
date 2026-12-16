/*
 * arch/x86_64/irq.c - Hardware interrupt (IRQ) handlers. See irq.h.
 */
#include "arch/x86_64/irq.h"

#include "arch/x86_64/idt.h"
#include "arch/x86_64/pic.h"
#include "kernel/console.h"
#include "kernel/panic.h"
#include "kernel/process.h"
#include "kernel/sched.h"
#include "lib/format.h"

#include <stddef.h>
#include <stdint.h>

_Static_assert(IDT_IRQ_BASE == PIC_MASTER_VECTOR, "the IRQ gates are where the PIC delivers");
_Static_assert(IDT_IRQ_COUNT == PIC_IRQ_COUNT, "one gate per PIC line");

static irq_handler_fn handlers[IDT_IRQ_COUNT];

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
    pic_unmask(irq);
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
    pic_end_of_interrupt(irq);
    /* After the end of interrupt: another thread may run before this one
     * returns from the interrupt. */
    sched_irq_exit();
    /* A user program asked to end goes now, holding nothing. */
    if ((frame->cs & 3) == 3 && sched_exit_requested()) {
        process_record_exit(sched_current_id(), PROCESS_STATUS_INTERRUPT);
        sched_exit();
    }
}
