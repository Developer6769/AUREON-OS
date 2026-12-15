/*
 * arch/x86_64/pic.c - The legacy 8259 PICs. See pic.h.
 */
#include "arch/x86_64/pic.h"

#include "arch/x86_64/io.h"

#include <stdbool.h>
#include <stdint.h>

/* I/O ports: command/status, and data (the interrupt mask register). */
#define PIC_MASTER_COMMAND 0x20
#define PIC_MASTER_DATA    0x21
#define PIC_SLAVE_COMMAND  0xa0
#define PIC_SLAVE_DATA     0xa1

/* Initialization command words. */
#define PIC_ICW1_INIT   0x10                    /* start initialization */
#define PIC_ICW1_ICW4   0x01                    /* an ICW4 follows */
#define PIC_ICW3_MASTER (1u << PIC_CASCADE_IRQ) /* slave on this line */
#define PIC_ICW3_SLAVE  PIC_CASCADE_IRQ         /* my cascade identity */
#define PIC_ICW4_8086   0x01                    /* 8086 mode, not MCS-80/85 */

/* Operation command words. */
#define PIC_OCW2_EOI      0x20 /* non-specific end of interrupt */
#define PIC_OCW3_READ_ISR 0x0b /* the next status read returns the ISR */

#define PIC_LINES_PER_CHIP 8
#define PIC_ALL_MASKED     0xff

static void write_init_word(uint16_t port, uint8_t value)
{
    outb(port, value);
    io_wait();
}

void pic_init(void)
{
    /* ICW1: start the init sequence; both chips now expect ICW2-4 on their
     * data ports. */
    write_init_word(PIC_MASTER_COMMAND, PIC_ICW1_INIT | PIC_ICW1_ICW4);
    write_init_word(PIC_SLAVE_COMMAND, PIC_ICW1_INIT | PIC_ICW1_ICW4);
    /* ICW2: the first vector of each chip. */
    write_init_word(PIC_MASTER_DATA, PIC_MASTER_VECTOR);
    write_init_word(PIC_SLAVE_DATA, PIC_SLAVE_VECTOR);
    /* ICW3: how the chips are wired together. */
    write_init_word(PIC_MASTER_DATA, PIC_ICW3_MASTER);
    write_init_word(PIC_SLAVE_DATA, PIC_ICW3_SLAVE);
    /* ICW4: 8086 mode, normal (not automatic) end of interrupt. */
    write_init_word(PIC_MASTER_DATA, PIC_ICW4_8086);
    write_init_word(PIC_SLAVE_DATA, PIC_ICW4_8086);

    /* After the init sequence the data port is the mask register again. */
    outb(PIC_MASTER_DATA, PIC_ALL_MASKED);
    outb(PIC_SLAVE_DATA, PIC_ALL_MASKED);
}

static uint16_t data_port_for(unsigned int irq)
{
    return irq < PIC_LINES_PER_CHIP ? PIC_MASTER_DATA : PIC_SLAVE_DATA;
}

static uint8_t bit_for(unsigned int irq)
{
    return (uint8_t)(1u << (irq % PIC_LINES_PER_CHIP));
}

void pic_mask(unsigned int irq)
{
    if (irq >= PIC_IRQ_COUNT) {
        return;
    }
    const uint16_t port = data_port_for(irq);
    outb(port, inb(port) | bit_for(irq));
}

void pic_unmask(unsigned int irq)
{
    if (irq >= PIC_IRQ_COUNT) {
        return;
    }
    const uint16_t port = data_port_for(irq);
    outb(port, inb(port) & (uint8_t)~bit_for(irq));
    if (irq >= PIC_LINES_PER_CHIP) {
        pic_unmask(PIC_CASCADE_IRQ);
    }
}

uint16_t pic_read_masks(void)
{
    return (uint16_t)(inb(PIC_MASTER_DATA) | (inb(PIC_SLAVE_DATA) << PIC_LINES_PER_CHIP));
}

void pic_end_of_interrupt(unsigned int irq)
{
    /* An IRQ of the slave is in service on both chips: on the slave as
     * itself, on the master as the cascade line. */
    if (irq >= PIC_LINES_PER_CHIP) {
        outb(PIC_SLAVE_COMMAND, PIC_OCW2_EOI);
    }
    outb(PIC_MASTER_COMMAND, PIC_OCW2_EOI);
}

/* The in-service register of the chip at `command_port`. */
static uint8_t read_in_service(uint16_t command_port)
{
    outb(command_port, PIC_OCW3_READ_ISR);
    return inb(command_port);
}

bool pic_handle_spurious(unsigned int irq)
{
    /* Only the lowest-priority line of each chip can be spurious. */
    const uint8_t lowest_priority = 1u << (PIC_LINES_PER_CHIP - 1);

    if (irq == PIC_LINES_PER_CHIP - 1) {
        return (read_in_service(PIC_MASTER_COMMAND) & lowest_priority) == 0;
    }
    if (irq == PIC_IRQ_COUNT - 1) {
        if ((read_in_service(PIC_SLAVE_COMMAND) & lowest_priority) != 0) {
            return false;
        }
        /* The master did see a real interrupt on its cascade line. */
        outb(PIC_MASTER_COMMAND, PIC_OCW2_EOI);
        return true;
    }
    return false;
}
