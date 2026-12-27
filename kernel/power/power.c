/*
 * kernel/power/power.c - Turning the machine off and restarting it. See power.h.
 */
#include "kernel/power/power.h"

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/io.h"
#include "kernel/ui/console.h"

#include <stdint.h>

/* ACPI PM1a control: SLP_TYP 5 (soft off) with SLP_EN, as QEMU, Bochs and
 * VirtualBox expect it, at each machine's PM1a control port. */
#define SLEEP_S5 0x2000
static const uint16_t pm1a_control_ports[] = {
    0x0604, /* QEMU q35 (ICH9 power management at 0x600) */
    0xb004, /* QEMU i440fx with old firmware, Bochs */
    0x4004, /* VirtualBox */
};

#define I8042_STATUS        0x64
#define I8042_COMMAND       0x64
#define I8042_INPUT_FULL    0x02
#define I8042_PULSE_RESET   0xfe
#define RESET_CONTROL       0xcf9
#define RESET_CONTROL_RESET 0x06 /* full reset: reset CPU, system reset */

__attribute__((noreturn)) static void halt_forever(void)
{
    cpu_disable_interrupts();
    for (;;) {
        __asm__ volatile("hlt");
    }
}

void power_off(void)
{
    cpu_disable_interrupts();
    for (unsigned int i = 0; i < sizeof pm1a_control_ports / sizeof pm1a_control_ports[0]; i++) {
        outw(pm1a_control_ports[i], SLEEP_S5);
    }
    console_write("[power] this machine did not power off; it is safe to turn off now\n");
    halt_forever();
}

void power_restart(void)
{
    cpu_disable_interrupts();
    /* The controller takes the command only once its input buffer is empty. */
    for (unsigned int i = 0; i < 100000 && (inb(I8042_STATUS) & I8042_INPUT_FULL); i++) {
    }
    outb(I8042_COMMAND, I8042_PULSE_RESET);
    for (volatile unsigned int i = 0; i < 1000000; i++) {
    }
    outb(RESET_CONTROL, RESET_CONTROL_RESET);
    for (volatile unsigned int i = 0; i < 1000000; i++) {
    }
    /* An empty IDT: the breakpoint cannot be delivered, nor the double
     * fault that follows, which is a triple fault. */
    const struct cpu_descriptor_table_pointer empty = {0, 0};
    cpu_load_idt(&empty);
    __asm__ volatile("int3");
    halt_forever();
}
