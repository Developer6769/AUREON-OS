/*
 * arch/x86_64/irq.h - Hardware interrupt (IRQ) handlers.
 *
 * IRQ 0-15 from the legacy PICs arrive on vectors 0x20-0x2f (see pic.h).
 * A driver registers one handler per line; registering unmasks the line.
 *
 * Every IRQ runs through an interrupt gate, so with interrupts disabled, on
 * the stack of the code it interrupted. Handlers must be short and must not
 * enable interrupts. irq_dispatch() sends the end of interrupt to the PIC
 * after the handler returns.
 *
 * An IRQ with no handler is a bug (a line was unmasked without one, or the
 * vector was raised in software): it is reported and the kernel panics. A
 * spurious IRQ 7 or 15 (see pic_handle_spurious()) is counted and ignored.
 */
#ifndef AUREON_ARCH_X86_64_IRQ_H
#define AUREON_ARCH_X86_64_IRQ_H

#include "arch/x86_64/interrupt_frame.h"

#include <stdint.h>

typedef void (*irq_handler_fn)(struct interrupt_frame *frame);

/* Install `handler` for `irq` and unmask the line. Panics if the line is out
 * of range or already has a handler. */
void irq_register(unsigned int irq, irq_handler_fn handler);

/* Called by interrupt_dispatch() for vectors IDT_IRQ_BASE to
 * IDT_IRQ_BASE + IDT_IRQ_COUNT - 1. */
void irq_dispatch(struct interrupt_frame *frame);

/* Spurious interrupts on IRQ 7 and 15 ignored since boot. */
uint64_t irq_spurious_count(void);

#endif /* AUREON_ARCH_X86_64_IRQ_H */
