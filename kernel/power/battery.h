/*
 * kernel/power/battery.h - The battery's charge, from the ACPI battery device
 * (PNP0C0A: its _STA, _BIX or _BIF, and _BST) and the AC adapter
 * (ACPI0003: _PSR), run by the AML interpreter.
 */
#ifndef AUREON_KERNEL_BATTERY_H
#define AUREON_KERNEL_BATTERY_H

#include <stdbool.h>
#include <stddef.h>

struct battery_state {
    bool present;         /* false: no battery found, or none in its bay */
    unsigned int percent; /* 0..100, when present */
    bool charging;
    bool on_ac; /* plugged in (true when there is no battery) */
};

/* Find the battery and the AC adapter in the ACPI namespace. */
void battery_init(void);

/* The battery: read again at most every few seconds. */
void battery_read(struct battery_state *out);

/* Read it now. */
void battery_refresh(struct battery_state *out);

/* The battery device's ACPI path, such as "\_SB_.BAT0"; false if none. */
bool battery_name(char *out, size_t size);

#endif /* AUREON_KERNEL_BATTERY_H */
