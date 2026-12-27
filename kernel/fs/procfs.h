/*
 * kernel/fs/procfs.h - /proc: files whose text the kernel writes when they
 * are read, about the system as it is now (version, uptime, memory, CPU,
 * threads, network, mounts). Read-only; kernel/fs/vfs.c serves them.
 */
#ifndef AUREON_KERNEL_PROCFS_H
#define AUREON_KERNEL_PROCFS_H

#include <stdbool.h>
#include <stddef.h>

#define PROCFS_PATH "/proc"

/* How many files there are, and the i-th one's name. */
size_t procfs_count(void);
const char *procfs_name(size_t i);

/* Whether `name` (without "/proc/") is one of them. */
bool procfs_exists(const char *name);

/* The file's text, in a new kmalloc()ed buffer; false if there is no such
 * file or no memory. */
bool procfs_read(const char *name, char **data, size_t *size);

#endif /* AUREON_KERNEL_PROCFS_H */
