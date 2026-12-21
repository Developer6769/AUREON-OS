/*
 * drivers/serial/uart16550.h - 16550-compatible UART driver (COM1).
 *
 * The serial port is the kernel's first and most reliable output channel: it
 * needs no memory management, no framebuffer and no interrupts, and QEMU can
 * redirect it to a terminal or file, which is how automated boot tests observe
 * the kernel.
 *
 * Current limitations:
 *   - COM1 (I/O port 0x3F8) only.
 *   - Polled transmit only; no receive path and no interrupts.
 *   - Not thread- or interrupt-safe (no locking exists yet).
 */
#ifndef AUREON_DRIVERS_SERIAL_UART16550_H
#define AUREON_DRIVERS_SERIAL_UART16550_H

#include <stdbool.h>

/*
 * Program COM1 for 115200 baud, 8 data bits, no parity, 1 stop bit, then run a
 * loopback self-test. Returns true if the UART answered correctly. On failure
 * the port is treated as absent and every write function becomes a no-op, so
 * callers never hang on missing hardware.
 */
bool uart16550_init(void);

/* True if uart16550_init() succeeded. */
bool uart16550_is_ready(void);

/* Raise IRQ 4 when bytes arrive. The handler only wakes readers; the line
 * stays raised until they read every byte (uart16550_read()), and the next
 * byte after that raises it again. */
void uart16550_enable_receive_interrupt(void);

/* Transmit one byte, translating '\n' to "\r\n" for terminal compatibility. */
void uart16550_putc(char c);

/* The next byte received, if one is waiting (polled: no interrupt). */
bool uart16550_read(char *c);

/* Transmit a NUL-terminated string. A NULL pointer is ignored. */
void uart16550_write(const char *str);

#endif /* AUREON_DRIVERS_SERIAL_UART16550_H */
