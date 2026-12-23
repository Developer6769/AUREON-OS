/*
 * drivers/storage/ahci.h - SATA disks through an AHCI controller.
 *
 * The controller is found on the PCI bus (class 01:06:01); its registers
 * are mapped uncached. The first port with a SATA disk (not a CD drive)
 * attached is used, and registered as block device "ahci0"
 * (kernel/block.h): reads and writes go through the block layer. Commands
 * are issued one at a time from slot 0: READ and WRITE DMA EXT, through a
 * bounce page, so any kernel buffer works. Their completion is polled for
 * until ahci_use_interrupts(), then waited for asleep. Calls from
 * different threads take turns.
 */
#ifndef AUREON_DRIVERS_STORAGE_AHCI_H
#define AUREON_DRIVERS_STORAGE_AHCI_H

#include <stdbool.h>
#include <stdint.h>

#define AHCI_SECTOR_SIZE 512

struct ahci_disk_info {
    uint64_t sectors;
    unsigned int port;
    char model[41]; /* from IDENTIFY, trailing spaces removed */
};

/* Find the controller and a disk. False if there is none (logged). */
bool ahci_init(void);

/* Whether ahci_init() found a disk, and what it is. */
bool ahci_disk(struct ahci_disk_info *info);

/* Let commands complete by the controller's MSI, so a waiting thread
 * sleeps instead of spinning; logged. Without MSI they stay polled. */
void ahci_use_interrupts(void);

/* Interrupts the controller has raised since ahci_use_interrupts(). */
uint64_t ahci_interrupt_count(void);

/* Commands that failed or timed out; each is tried once more. */
uint64_t ahci_error_count(void);

#endif /* AUREON_DRIVERS_STORAGE_AHCI_H */
