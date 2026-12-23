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

#include <stdbool.h>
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

/* Read or write a 32-bit configuration register (offset a multiple of 4). */
uint32_t pci_read32(const struct pci_function *function, uint8_t offset);
void pci_write32(const struct pci_function *function, uint8_t offset, uint32_t value);

/* The first recorded function of this class, subclass and programming
 * interface, or NULL. */
const struct pci_function *pci_find_class(uint8_t class_code, uint8_t subclass, uint8_t prog_if);

/* Have the function signal with MSI: one message, `vector` to the local
 * APIC `apic_id`, fixed delivery, edge. False if it has no MSI capability. */
bool pci_enable_msi(const struct pci_function *function, uint8_t apic_id, uint8_t vector);

/* The physical address in memory BAR `n` (0-5), 64-bit ones included; 0 if
 * it is an I/O BAR, unset, or not there. */
uint64_t pci_memory_bar(const struct pci_function *function, unsigned int n);

/* The same as pci_enable_msi() with MSI-X: entry 0 of its table sends
 * `vector` to `apic_id`; the other entries stay masked. The device still has
 * to be told which of its events use entry 0. */
bool pci_enable_msix(const struct pci_function *function, uint8_t apic_id, uint8_t vector);

#define PCI_REG_COMMAND           0x04
#define PCI_COMMAND_IO            (1u << 0)
#define PCI_COMMAND_MEMORY        (1u << 1)
#define PCI_COMMAND_BUS_MASTER    (1u << 2)
#define PCI_COMMAND_NO_INTERRUPTS (1u << 10)
#define PCI_REG_BAR(n)            (0x10 + 4 * (n))
#define PCI_REG_CAPABILITIES      0x34
#define PCI_STATUS_CAPABILITIES   (1u << 4)
#define PCI_CAPABILITY_MSI        0x05
#define PCI_CAPABILITY_MSIX       0x11
#define PCI_MSIX_ENABLE           (1u << 15)
#define PCI_MSIX_FUNCTION_MASK    (1u << 14)
#define PCI_MSI_ENABLE            (1u << 0)
#define PCI_MSI_MESSAGES          (7u << 4) /* Multiple Message Enable */
#define PCI_MSI_64BIT             (1u << 7)

#endif /* AUREON_DRIVERS_PCI_PCI_H */
