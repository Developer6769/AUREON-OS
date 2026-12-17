/*
 * kernel/acpi.h - The ACPI tables: the DSDT and SSDTs, run by the AML
 * interpreter (lib/aml.c), with the embedded controller that laptops keep
 * their battery behind.
 */
#ifndef AUREON_KERNEL_ACPI_H
#define AUREON_KERNEL_ACPI_H

#include <stdbool.h>
#include <stdint.h>

/* Find the tables from the RSDP's address (physical or through the HHDM;
 * 0: none), load them, start the embedded controller and the devices.
 * False if there are no tables. */
bool acpi_init(uint64_t rsdp_address);

/* Whether acpi_init() loaded a namespace. */
bool acpi_ready(void);

#endif /* AUREON_KERNEL_ACPI_H */
