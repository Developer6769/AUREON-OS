/*
 * arch/x86_64/pic.h - The legacy 8259 programmable interrupt controllers.
 *
 * PC-compatible machines (QEMU's q35 included) still have two cascaded 8259
 * PICs. Each takes 8 interrupt request lines (IRQs) from devices: the master
 * handles IRQ 0-7, the slave IRQ 8-15 and passes them to the master on IRQ 2.
 *
 * At reset, the master delivers its IRQs on vectors 0x08-0x0f, which in
 * protected and long mode belong to CPU exceptions: a timer tick would look
 * like a double fault. So the PICs are reprogrammed to deliver IRQ 0-15 on
 * vectors 0x20-0x2f, right after the 32 exception vectors, and every line
 * starts masked. A driver unmasks its line once its handler is registered
 * (see irq.h).
 *
 * Reference: Intel 8259A datasheet; OSDev wiki "8259 PIC".
 */
#ifndef AUREON_ARCH_X86_64_PIC_H
#define AUREON_ARCH_X86_64_PIC_H

#include <stdbool.h>
#include <stdint.h>

#define PIC_IRQ_COUNT     16
#define PIC_MASTER_VECTOR 0x20 /* IRQ 0-7  -> vectors 0x20-0x27 */
#define PIC_SLAVE_VECTOR  0x28 /* IRQ 8-15 -> vectors 0x28-0x2f */
#define PIC_CASCADE_IRQ   2    /* the master line the slave is wired to */

/*
 * Reinitialize both PICs to deliver on PIC_MASTER_VECTOR/PIC_SLAVE_VECTOR,
 * with every IRQ masked. Run with interrupts disabled.
 */
void pic_init(void);

/* Mask (disable) or unmask (enable) one IRQ line. Unmasking an IRQ of the
 * slave also unmasks the cascade line on the master. */
void pic_mask(unsigned int irq);
void pic_unmask(unsigned int irq);

/* Both interrupt mask registers, read from the PICs: slave in bits 8-15. A
 * set bit is a masked line. */
uint16_t pic_read_masks(void);

/* Tell the PIC(s) that the handler for `irq` is done, so they deliver the
 * next interrupt of the same or lower priority. */
void pic_end_of_interrupt(unsigned int irq);

/*
 * True if an interrupt on IRQ 7 or 15 is spurious: the line was deasserted
 * before the CPU acknowledged it, so the PIC reported its lowest-priority
 * line without setting its in-service bit. A spurious interrupt must not be
 * handled, and must not be acknowledged on the PIC that raised it (a
 * spurious IRQ 15 still needs an EOI on the master, for the cascade line);
 * this function sends that EOI itself.
 */
bool pic_handle_spurious(unsigned int irq);

#endif /* AUREON_ARCH_X86_64_PIC_H */
