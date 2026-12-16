/*
 * arch/x86_64/io.h - x86 port-mapped I/O.
 *
 * x86 has a separate 16-bit I/O address space, accessed only through the IN and
 * OUT instructions. Legacy devices such as the 16550 UART (COM1 at 0x3F8), the
 * PIC and the PIT live there. These wrappers are the only place the kernel
 * should spell out IN/OUT.
 *
 * The "memory" clobber stops the compiler from reordering ordinary memory
 * accesses across a port access, which matters when a device reads or writes
 * RAM as a side effect of the I/O.
 */
#ifndef AUREON_ARCH_X86_64_IO_H
#define AUREON_ARCH_X86_64_IO_H

#include <stdint.h>

static inline void outb(uint16_t port, uint8_t value)
{
    __asm__ volatile("outb %0, %1" : : "a"(value), "Nd"(port) : "memory");
}

static inline uint8_t inb(uint16_t port)
{
    uint8_t value;
    __asm__ volatile("inb %1, %0" : "=a"(value) : "Nd"(port) : "memory");
    return value;
}

static inline void outw(uint16_t port, uint16_t value)
{
    __asm__ volatile("outw %0, %1" : : "a"(value), "Nd"(port) : "memory");
}

static inline uint16_t inw(uint16_t port)
{
    uint16_t value;
    __asm__ volatile("inw %1, %0" : "=a"(value) : "Nd"(port) : "memory");
    return value;
}

static inline void outl(uint16_t port, uint32_t value)
{
    __asm__ volatile("outl %0, %1" : : "a"(value), "Nd"(port) : "memory");
}

static inline uint32_t inl(uint16_t port)
{
    uint32_t value;
    __asm__ volatile("inl %1, %0" : "=a"(value) : "Nd"(port) : "memory");
    return value;
}

/*
 * Give a slow legacy device (such as the 8259 PIC) time to act on the last
 * port write. Port 0x80 is the POST diagnostic port: writing to it has no
 * effect, but the write itself takes about a microsecond on the ISA bus.
 */
static inline void io_wait(void)
{
    outb(0x80, 0);
}

#endif /* AUREON_ARCH_X86_64_IO_H */
