/*
 * drivers/serial/uart16550.c - 16550-compatible UART driver (COM1).
 *
 * Register reference: the National Semiconductor PC16550D datasheet. The UART
 * exposes eight byte-wide registers at consecutive I/O ports starting at its
 * base address. Some offsets select a different register depending on whether
 * the access is a read or write, or on the DLAB bit in the line control
 * register.
 */
#include "drivers/serial/uart16550.h"

#include "arch/x86_64/io.h"

#include <stddef.h>
#include <stdint.h>

#define COM1_BASE 0x3F8

/* Register offsets from the base port. */
#define REG_DATA        0 /* DLAB=0: transmit (write) / receive (read) buffer */
#define REG_INT_ENABLE  1 /* DLAB=0: interrupt enable */
#define REG_DIVISOR_LO  0 /* DLAB=1: baud divisor, low byte */
#define REG_DIVISOR_HI  1 /* DLAB=1: baud divisor, high byte */
#define REG_FIFO_CTRL   2 /* write: FIFO control */
#define REG_LINE_CTRL   3
#define REG_MODEM_CTRL  4
#define REG_LINE_STATUS 5

/* Line control register bits. */
#define LCR_8N1  0x03 /* 8 data bits, no parity, 1 stop bit */
#define LCR_DLAB 0x80 /* divisor latch access: offsets 0/1 become the divisor */

/* FIFO control: enable, clear RX and TX FIFOs, 14-byte receive threshold. */
#define FCR_ENABLE_AND_CLEAR 0xC7

/* Modem control register bits. */
#define MCR_DTR      0x01
#define MCR_RTS      0x02
#define MCR_OUT1     0x04
#define MCR_OUT2     0x08
#define MCR_LOOPBACK 0x10

/* Line status: transmit holding register empty (ready to accept a byte). */
#define LSR_DATA_READY 0x01
#define LSR_TX_EMPTY   0x20

/* Interrupt enable: received data (or the FIFO's timeout with data in it). */
#define IER_RECEIVED 0x01

/*
 * The UART divides a 1.8432 MHz clock by 16, giving 115200 baud at divisor 1.
 * QEMU ignores the rate, but real hardware and terminals do not.
 */
#define UART_BASE_BAUD 115200
#define TARGET_BAUD    115200
#define BAUD_DIVISOR   (UART_BASE_BAUD / TARGET_BAUD)

/* Arbitrary byte the loopback self-test sends to itself. */
#define LOOPBACK_TEST_BYTE 0xAE

/*
 * Upper bound on status polls per transmitted byte. At 115200 baud one byte
 * takes about 87 microseconds; this is far more than that on any real CPU, but
 * it guarantees a wedged or absent UART can never hang the kernel.
 */
#define TX_SPIN_LIMIT 100000

static bool uart_ready = false;

static inline void uart_write_reg(uint16_t offset, uint8_t value)
{
    outb((uint16_t)(COM1_BASE + offset), value);
}

static inline uint8_t uart_read_reg(uint16_t offset)
{
    return inb((uint16_t)(COM1_BASE + offset));
}

bool uart16550_init(void)
{
    uart_ready = false;

    /* Interrupts stay off: there is no IDT yet, and this driver polls. */
    uart_write_reg(REG_INT_ENABLE, 0x00);

    /* Set the baud rate through the divisor latch. */
    uart_write_reg(REG_LINE_CTRL, LCR_DLAB);
    uart_write_reg(REG_DIVISOR_LO, (uint8_t)(BAUD_DIVISOR & 0xFF));
    uart_write_reg(REG_DIVISOR_HI, (uint8_t)((BAUD_DIVISOR >> 8) & 0xFF));

    /* Clearing DLAB while setting the frame format restores normal registers. */
    uart_write_reg(REG_LINE_CTRL, LCR_8N1);
    uart_write_reg(REG_FIFO_CTRL, FCR_ENABLE_AND_CLEAR);

    /*
     * Self-test: in loopback mode the transmitter feeds the receiver directly,
     * so a byte written must read back unchanged. If no UART is present the
     * port typically reads back 0xFF and the test fails.
     */
    uart_write_reg(REG_MODEM_CTRL, MCR_LOOPBACK | MCR_RTS | MCR_OUT1 | MCR_OUT2);
    uart_write_reg(REG_DATA, LOOPBACK_TEST_BYTE);
    if (uart_read_reg(REG_DATA) != LOOPBACK_TEST_BYTE) {
        return false;
    }

    /* Normal operation. OUT2 (the IRQ gate) stays clear: no interrupts yet. */
    uart_write_reg(REG_MODEM_CTRL, MCR_DTR | MCR_RTS);

    uart_ready = true;
    return true;
}

void uart16550_enable_receive_interrupt(void)
{
    if (!uart_ready) {
        return;
    }
    uart_write_reg(REG_INT_ENABLE, IER_RECEIVED);
    uart_write_reg(REG_MODEM_CTRL, MCR_DTR | MCR_RTS | MCR_OUT2); /* OUT2 gates the IRQ */
}

bool uart16550_is_ready(void)
{
    return uart_ready;
}

static void uart_transmit(uint8_t byte)
{
    for (uint32_t spins = 0; spins < TX_SPIN_LIMIT; spins++) {
        if (uart_read_reg(REG_LINE_STATUS) & LSR_TX_EMPTY) {
            uart_write_reg(REG_DATA, byte);
            return;
        }
    }
    /* Timed out: drop the byte rather than hang. Nothing to report it to yet. */
}

bool uart16550_read(char *c)
{
    if (!uart_ready || (uart_read_reg(REG_LINE_STATUS) & LSR_DATA_READY) == 0) {
        return false;
    }
    *c = (char)uart_read_reg(REG_DATA);
    return true;
}

void uart16550_putc(char c)
{
    if (!uart_ready) {
        return;
    }
    if (c == '\n') {
        uart_transmit((uint8_t)'\r');
    }
    uart_transmit((uint8_t)c);
}

void uart16550_write(const char *str)
{
    if (str == NULL) {
        return;
    }
    while (*str != '\0') {
        uart16550_putc(*str++);
    }
}
