/*
 * drivers/storage/ahci.h - SATA disks through an AHCI controller.
 *
 * The controller is found on the PCI bus (class 01:06:01); its registers
 * are mapped uncached. The first port with a SATA disk (not a CD drive)
 * attached is used. Commands are issued one at a time from slot 0 and
 * polled for, with no interrupts: READ and WRITE DMA EXT, through a bounce
 * page, so any kernel buffer works. Calls from different threads take
 * turns.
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

/* Read or write `count` sectors from `lba` to or from `buffer`. False on a
 * device error, a timeout, or sectors past the end of the disk. */
/* Let commands complete by the controller's MSI, so a waiting thread
 * sleeps instead of spinning; logged. Without MSI they stay polled. */
void ahci_use_interrupts(void);

/* Interrupts the controller has raised since ahci_use_interrupts(). */
uint64_t ahci_interrupt_count(void);

bool ahci_read(uint64_t lba, uint32_t count, void *buffer);
bool ahci_write(uint64_t lba, uint32_t count, const void *buffer);

#endif /* AUREON_DRIVERS_STORAGE_AHCI_H */
