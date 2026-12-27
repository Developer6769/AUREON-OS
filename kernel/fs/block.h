/*
 * kernel/fs/block.h - Block devices: disks the VFS reads and writes by sector,
 * whichever driver serves them (docs/io/BLOCK_LAYER.md).
 *
 * A driver fills a struct block_device (name, sector size and count, read
 * and write functions with their context) and registers it once it found
 * the disk. block_read() and block_write() check every request against the
 * device's size, with overflow, before the driver sees it. Registration
 * happens while the kernel starts (one thread); devices are never removed
 * (no hot-plug), so a pointer from block_find() stays valid.
 *
 * No hardware access: also compiled into the host-side unit tests
 * (tests/unit/test_block.c).
 */
#ifndef AUREON_KERNEL_BLOCK_H
#define AUREON_KERNEL_BLOCK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define BLOCK_DEVICES_MAX  8
#define BLOCK_NAME_MAX     15 /* "ahci0", "ram0" */
#define BLOCK_MODEL_MAX    40
#define BLOCK_SECTOR_SIZE  512    /* the only size the file systems take */
#define BLOCK_TRANSFER_MAX 65535u /* sectors in one request */

struct block_device {
    char name[BLOCK_NAME_MAX + 1];
    char model[BLOCK_MODEL_MAX + 1]; /* what the device calls itself */
    uint32_t sector_size;
    uint64_t sectors;
    void *context; /* the driver's, passed back to read and write */
    bool (*read)(void *context, uint64_t lba, uint32_t count, void *buffer);
    bool (*write)(void *context, uint64_t lba, uint32_t count, const void *buffer);
    bool (*flush)(void *context); /* NULL: the device has no cache of its own */
};

/* Add a copy of `device`; it gets its name's place in the order of
 * registration. False if the table is full, the name is empty, taken or
 * too long, the sector size is not BLOCK_SECTOR_SIZE, or a function is
 * missing. */
bool block_register(const struct block_device *device);

size_t block_count(void);

/* The `index`th registered device, or NULL. */
const struct block_device *block_at(size_t index);

/* The device called `name`, or NULL. */
const struct block_device *block_find(const char *name);

/* Read or write `count` sectors from `lba`; false, without calling the
 * driver, if `count` is 0 or over BLOCK_TRANSFER_MAX or the range runs past
 * the end of the device; otherwise the driver's answer. */
bool block_read(const struct block_device *device, uint64_t lba, uint32_t count, void *buffer);
bool block_write(const struct block_device *device, uint64_t lba, uint32_t count,
                 const void *buffer);

/* Every write that returned true onto the medium, past the disk's cache.
 * False if the disk could not. */
bool block_flush(const struct block_device *device);

/* For the unit tests: forget every device. */
void block_reset(void);

#endif
