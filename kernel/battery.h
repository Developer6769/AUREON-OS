/*
 * kernel/battery.h - The battery's charge, where it can be read.
 *
 * There is no ACPI interpreter yet, so the battery's _BST method cannot be
 * run. What works without one: VirtualBox's ACPI device, whose battery
 * registers (the host's own battery) sit at fixed I/O ports. They are only
 * touched once the ACPI tables say the machine is VirtualBox.
 */
#ifndef AUREON_KERNEL_BATTERY_H
#define AUREON_KERNEL_BATTERY_H

#include <stdbool.h>
#include <stdint.h>

struct battery_state {
    bool present;         /* false: no battery found, or none can be read */
    unsigned int percent; /* 0..100, when present */
    bool charging;
    bool on_ac; /* plugged in (true when there is no battery) */
};

/* Look at the ACPI tables from the RSDP's address, physical or through
 * the HHDM (0: none). */
void battery_init(uint64_t rsdp_address);

/* The battery now. */
void battery_read(struct battery_state *out);

#endif /* AUREON_KERNEL_BATTERY_H */
