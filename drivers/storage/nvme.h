/*
 * drivers/storage/nvme.h - NVMe disks: the first controller on the PCI bus
 * (class 01:08:02) and its namespace 1, as block device "nvme0"
 * (kernel/block.h).
 *
 * One admin queue and one pair of I/O queues, one command at a time, through
 * a bounce page, so any kernel buffer works. Calls from different threads
 * take turns.
 */
#ifndef AUREON_DRIVERS_STORAGE_NVME_H
#define AUREON_DRIVERS_STORAGE_NVME_H

struct pci_driver;

extern const struct pci_driver nvme_driver;

#endif /* AUREON_DRIVERS_STORAGE_NVME_H */
