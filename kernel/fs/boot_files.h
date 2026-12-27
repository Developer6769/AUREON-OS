/*
 * kernel/fs/boot_files.h - The files AUREON OS booted from, for `install`:
 * the kernel itself and the modules Limine loaded with it (its UEFI loader
 * and configuration, see boot/limine.conf), each with the path it has on a
 * boot disk.
 */
#ifndef AUREON_KERNEL_BOOT_FILES_H
#define AUREON_KERNEL_BOOT_FILES_H

#include <stddef.h>
#include <stdint.h>

struct limine_file;
struct limine_module_response;

#define BOOT_FILE_PATH_MAX 64
#define BOOT_FILES_MAX     8

struct boot_file {
    const uint8_t *data; /* in memory Limine keeps (not reclaimed) */
    size_t size;
    char path[BOOT_FILE_PATH_MAX]; /* on the boot disk, without the leading '/' */
};

/* Note the files, early in boot: Limine's records of them are in memory
 * that is reclaimed later. Either argument may be NULL. */
void boot_files_capture(const struct limine_file *kernel,
                        const struct limine_module_response *modules);

size_t boot_files_count(void);
const struct boot_file *boot_file_at(size_t index);

#endif /* AUREON_KERNEL_BOOT_FILES_H */
