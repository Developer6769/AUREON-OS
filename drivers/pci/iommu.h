/*
 * drivers/pci/iommu.h - DMA isolation with Intel VT-d.
 *
 * With the unit on, a PCI device reaches only the pages that dma_alloc()
 * (pci.h) gave to it, at their physical addresses, and the ranges firmware
 * reserved for it; everything else it reads or writes is blocked and
 * reported. A device without a driver reaches nothing. The interrupts it
 * sends are not checked (no interrupt remapping).
 */
#ifndef AUREON_DRIVERS_PCI_IOMMU_H
#define AUREON_DRIVERS_PCI_IOMMU_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct pci_function;

/* Switch on the unit that the ACPI DMAR table (`length` bytes) describes;
 * after pci_scan(), before any driver. False, logged, if it cannot be used:
 * devices then reach all memory, as without one. */
bool iommu_init(const uint8_t *dmar, size_t length);

bool iommu_active(void);

/* Let a device reach `pages` pages from `address`, or no longer. Mapping
 * fails without memory for the tables or on an address too large for them.
 * Both do nothing while the unit is off. */
bool iommu_map(const struct pci_function *function, uint64_t address, uint64_t pages);
void iommu_unmap(const struct pci_function *function, uint64_t address, uint64_t pages);

/* With the unit on and QEMU's "edu" test device present: have the device copy
 * to memory it was given, which must work, and to a page it was not, which
 * must not change the page and must be reported. Panics otherwise. */
void iommu_self_test(void);

/* Accesses blocked since boot (once too many were, no longer counted). */
uint64_t iommu_blocked_count(void);

#endif /* AUREON_DRIVERS_PCI_IOMMU_H */
