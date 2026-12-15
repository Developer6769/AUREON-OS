/*
 * drivers/pci/pci.h - Finding the devices on the PCI bus.
 *
 * pci_scan() reads configuration space through the legacy ports (see
 * pci_config.h) for every bus, device and function, and records each
 * function that answers. Devices are only found and described: nothing is
 * configured, and no driver is attached yet.
 */
#ifndef AUREON_DRIVERS_PCI_PCI_H
#define AUREON_DRIVERS_PCI_PCI_H

#include "drivers/pci/pci_config.h"

#include <stddef.h>
#include <stdint.h>

/* Functions recorded at most; more are counted but not kept. */
#define PCI_MAX_FUNCTIONS 64

/* Scan every bus. Returns the number of functions found, including any
 * past PCI_MAX_FUNCTIONS. Run once; a second call scans again. */
size_t pci_scan(void);

/* The functions recorded by the last scan, in bus, device, function order. */
size_t pci_function_count(void);
const struct pci_function *pci_function_at(size_t index);

#endif /* AUREON_DRIVERS_PCI_PCI_H */
