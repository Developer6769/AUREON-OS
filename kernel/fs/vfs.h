/*
 * kernel/fs/vfs.h - One tree of files over the filesystems the kernel has.
 *
 * The tree lives in memory (lib/fs/ramfs.h), and the disk's FAT or ext2, when
 * there is one, is mounted at /disk (kernel/fs/mount.h: the mounts, and what a
 * file system provides). Every
 * path given here is canonical and absolute (see lib/fs/path.h); the shell
 * resolves what is typed against its current directory first.
 *
 * Calls from different threads take turns.
 *
 * Every file has an owner and permission bits, checked in every call here
 * that takes a path against the user the calling thread runs as (sched_current_uid()); root
 * may do anything. A path needs search permission (x) on each directory
 * above it; making or removing an entry needs write permission on its
 * directory, and in one with the sticky bit (/tmp) only the entry's or the
 * directory's owner may remove it. The execute bit of files is not looked
 * at: a program that can be read can be run. There are no groups: the
 * group's bits are kept and shown, and give nobody anything.
 *
 * FAT keeps no owners, so on it they follow from the path: /disk/etc is
 * root's alone, /disk/home/NAME is NAME's alone, and the rest is root's,
 * for everyone to read. ext2 has its own; /proc is for reading, /dev for
 * everyone.
 */
#ifndef AUREON_KERNEL_VFS_H
#define AUREON_KERNEL_VFS_H

#include "lib/fs/fat.h"
#include "lib/fs/path.h"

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
    VFS_DENIED,    /* the permissions do not allow it */
    VFS_NO_OWNERS, /* chmod or chown where they are fixed */
};

struct vfs_stat {
    bool directory;
    uint64_t size;
    uint32_t uid;  /* the owner */
    uint16_t mode; /* permission bits, as chmod takes them */
};

/* What permission bits allow, for the owner (<< 6) and for others. */
#define VFS_READ   4u
#define VFS_WRITE  2u
#define VFS_SEARCH 1u /* pass through a directory */
#define VFS_STICKY 01000u

struct vfs_mount;

typedef void (*vfs_list_fn)(void *context, const char *name, bool directory, uint64_t size);

/* The tree in memory: /bin with the built-in programs, /home, /tmp, an
 * empty /disk, and /readme.txt. */
void vfs_init(void);

/* Mount the disk's FAT or ext2 filesystem at /disk, logging the result. */
enum vfs_error vfs_mount_disk(void);

/* Whether the disk's first MiB is all zeros. Anything a PC keeps on a disk (a
 * partition table, a filesystem) begins there. False if it cannot be read. */
bool vfs_disk_blank(void);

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

/* "FAT12", "FAT16", "FAT32" or "ext2": the mounted disk's filesystem (""
 * if none). */
const char *vfs_disk_type(void);

/* Whether a disk is mounted that could be written then: ext2 can be
 * read-only. */
bool vfs_disk_keeps_files(void);

/* Bytes of file data in memory. */
size_t vfs_memory_bytes(void);

enum vfs_error vfs_stat(const char *path, struct vfs_stat *stat);

/* Whether the caller may do `want` (VFS_READ, ...) with what is at `path`:
 * VFS_OK, VFS_DENIED, or VFS_NOT_FOUND. */
enum vfs_error vfs_access(const char *path, unsigned int want);

/* Change the permission bits (the owner or root), or the owner (root). */
enum vfs_error vfs_chmod(const char *path, uint16_t mode);
enum vfs_error vfs_chown(const char *path, uint32_t uid);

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

/*
 * An open file or directory: the one that was at the path when it was opened,
 * whatever is there later. In memory it outlives its name: removed, it can
 * be used until it is closed. On the disk, whose file systems free a file
 * with its name, it is VFS_NOT_FOUND once it was removed or the disk
 * unmounted. The permissions are checked when it is opened.
 */
struct vfs_file {
    char path[PATH_MAX_LENGTH + 1]; /* "": not open */
    const struct vfs_mount *mount;  /* the one it is on; not valid once gone */
    const char *inside;             /* its path there: a part of `path`, or "/" */
    void *node;                     /* held, if its file system can (memory) */
    bool made;                      /* in /proc or /dev: by name alone */
    bool gone;                      /* removed from the disk, or unmounted */
    struct vfs_file *next;          /* all that are open */
};

enum vfs_open_mode {
    VFS_OPEN_READ,
    VFS_OPEN_WRITE,  /* made if missing, emptied */
    VFS_OPEN_APPEND, /* made if missing, kept */
    VFS_OPEN_DIRECTORY,
};

/* Open `path` into *file, which stays where it is until vfs_close(). After
 * an error there is nothing to close. */
enum vfs_error vfs_open(struct vfs_file *file, const char *path, enum vfs_open_mode mode);
void vfs_close(struct vfs_file *file);

/* As vfs_read(), vfs_write() with `append`, vfs_write_at() and vfs_list(). */
enum vfs_error vfs_file_read(const struct vfs_file *file, uint64_t offset, void *buffer,
                             size_t size, size_t *done);
enum vfs_error vfs_file_append(const struct vfs_file *file, const void *data, size_t size);
enum vfs_error vfs_file_write_at(const struct vfs_file *file, uint64_t offset, const void *data,
                                 size_t size);
enum vfs_error vfs_file_list(const struct vfs_file *file, vfs_list_fn callback, void *context);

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
