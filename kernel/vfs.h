/*
 * kernel/vfs.h - One tree of files over the filesystems the kernel has.
 *
 * The tree lives in memory (lib/ramfs.h), and the SATA disk's FAT32
 * filesystem (lib/fat.h), when there is one, appears under /disk. Every
 * path given here is canonical and absolute (see lib/path.h); the shell
 * resolves what is typed against its current directory first.
 *
 * Calls from different threads take turns.
 */
#ifndef AUREON_KERNEL_VFS_H
#define AUREON_KERNEL_VFS_H

#include "lib/fat.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define VFS_DISK_PATH "/disk"
#define VFS_READ_MAX  (8u * 1024u * 1024u) /* bytes vfs_read_all() reads at most */

enum vfs_error {
    VFS_OK = 0,
    VFS_NOT_FOUND,
    VFS_EXISTS,
    VFS_NOT_DIRECTORY,
    VFS_IS_DIRECTORY,
    VFS_NOT_EMPTY,
    VFS_BAD_NAME,
    VFS_NO_MEMORY,
    VFS_TOO_BIG,
    VFS_BUSY,
    VFS_IO_ERROR,
    VFS_FULL,
    VFS_DAMAGED,
    VFS_NO_DISK,
    VFS_NOT_FAT,
    VFS_DISK_TOO_SMALL,
    VFS_READ_ONLY, /* in /proc */
};

struct vfs_stat {
    bool directory;
    uint64_t size;
};

typedef void (*vfs_list_fn)(void *context, const char *name, bool directory, uint64_t size);

/* The tree in memory: /bin with the built-in programs, /home, /tmp, an
 * empty /disk, and /readme.txt. */
void vfs_init(void);

/* Mount the disk's FAT32 filesystem at /disk, logging the result. */
enum vfs_error vfs_mount_disk(void);

/* Write an empty FAT32 filesystem over the whole disk, then mount it. */
enum vfs_error vfs_format_disk(const char *label);

/* Take the disk's filesystem away from /disk (everything written is on
 * the disk already). VFS_NO_DISK if nothing is mounted. */
enum vfs_error vfs_unmount_disk(void);

/* Check the mounted disk's filesystem (see fat_check()); with `fix`, free
 * lost clusters. VFS_NO_DISK if nothing is mounted. */
enum vfs_error vfs_check_disk(bool fix, struct fat_check *report, fat_problem_fn problem,
                              void *context);

/* Whether the disk is mounted; its label and sizes in bytes if so. */
bool vfs_disk_usage(char label[12], uint64_t *total, uint64_t *free);

/* "FAT12", "FAT16" or "FAT32": the mounted disk's filesystem ("" if none). */
const char *vfs_disk_type(void);

/* Bytes of file data in memory. */
size_t vfs_memory_bytes(void);

enum vfs_error vfs_stat(const char *path, struct vfs_stat *stat);

/* List a directory (ramfs: sorted by name; FAT: in on-disk order). */
enum vfs_error vfs_list(const char *path, vfs_list_fn callback, void *context);

/* A whole file, in a kmalloc()ed buffer (*data, which the caller frees;
 * NULL for an empty file). */
enum vfs_error vfs_read_all(const char *path, void **data, size_t *size);

/* Read up to `size` bytes of the file at `path`, from byte `offset`, into
 * `buffer`; *done is how many (0 at or past the end). Unlike
 * vfs_read_all(), it allocates nothing for a file on the disk or in
 * memory, and works on files of any size. */
enum vfs_error vfs_read(const char *path, uint64_t offset, void *buffer, size_t size, size_t *done);

/* Replace a file's contents, or add to its end; made if missing. */
enum vfs_error vfs_write(const char *path, const void *data, size_t size, bool append);

/* Write `size` bytes at `offset`, over what is there, growing the file (a
 * gap before `offset` reads as zeros). The file must exist. VFS_TOO_BIG if
 * the end would pass VFS_WRITE_AT_MAX. */
#define VFS_WRITE_AT_MAX (16u << 20)
enum vfs_error vfs_write_at(const char *path, uint64_t offset, const void *data, size_t size);

enum vfs_error vfs_mkdir(const char *path);

/* Remove a file or an empty directory; not `cwd` or a directory above it. */
enum vfs_error vfs_remove(const char *path, const char *cwd);

const char *vfs_error_name(enum vfs_error error);

#endif /* AUREON_KERNEL_VFS_H */
