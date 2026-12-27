/*
 * kernel/power/power.h - Turning the machine off and restarting it.
 */
#ifndef AUREON_KERNEL_POWER_H
#define AUREON_KERNEL_POWER_H

/*
 * Power off. Tries the ACPI sleep-state-5 writes of the common virtual
 * machines (QEMU's q35 and i440fx, Bochs, VirtualBox); real hardware needs
 * the values from the ACPI tables, which are not read yet. If nothing
 * works, says so and halts.
 */
__attribute__((noreturn)) void power_off(void);

/*
 * Restart. Tries the keyboard controller's reset line, then the chipset's
 * reset control register (port 0xcf9), then a triple fault, which every
 * x86 CPU answers with a reset.
 */
__attribute__((noreturn)) void power_restart(void);

#endif /* AUREON_KERNEL_POWER_H */
