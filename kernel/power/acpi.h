/*
 * kernel/power/acpi.h - The ACPI tables: the DSDT and SSDTs, run by the AML
 * interpreter (lib/acpi/aml.c), with the embedded controller that laptops keep
 * their battery behind.
 */
#ifndef AUREON_KERNEL_ACPI_H
#define AUREON_KERNEL_ACPI_H

#include <stdbool.h>
#include <stdint.h>

struct madt_info;

/* Find the tables from the RSDP's address (physical or through the HHDM;
 * 0: none), load them, start the embedded controller and the devices.
 * False if there are no tables. */
bool acpi_init(uint64_t rsdp_address);

/* A copy (kfree it) of the first table with this 4-letter signature, its
 * checksum not checked, or NULL. Works before acpi_init(). */
uint8_t *acpi_copy_table(uint64_t rsdp_address, const char *signature, uint32_t *length);

/* Whether acpi_init() loaded a namespace. */
bool acpi_ready(void);

/* The MADT as acpi_init() found it, or NULL if there was none (or it was
 * malformed). Read only: nothing routes interrupts by it yet. */
const struct madt_info *acpi_madt(void);

#endif /* AUREON_KERNEL_ACPI_H */
