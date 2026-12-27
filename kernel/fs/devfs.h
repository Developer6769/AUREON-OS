/*
 * kernel/fs/devfs.h - /dev: files that are devices.
 *
 *   null     reads as empty; what is written is thrown away
 *   zero     reads as 512 zero bytes; writes are thrown away
 *   random   reads as 64 random bytes (from the CPU's RDRAND, or else its
 *            time stamp counter); writes are thrown away
 *   console  writing prints on the screen; reads as empty
 */
#ifndef AUREON_KERNEL_DEVFS_H
#define AUREON_KERNEL_DEVFS_H

#include <stdbool.h>
#include <stddef.h>

#define DEVFS_PATH "/dev"

size_t devfs_count(void);
const char *devfs_name(size_t i);
bool devfs_exists(const char *name);

/* The device's contents, kmalloc'd (to kfree). False if there is no such
 * device, or no memory. */
bool devfs_read(const char *name, char **data, size_t *size);

/* Write to the device. False if there is no such device. */
bool devfs_write(const char *name, const void *data, size_t size);

#endif /* AUREON_KERNEL_DEVFS_H */
