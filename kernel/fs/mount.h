/*
 * kernel/fs/mount.h - What is mounted where, and what a file system does.
 *
 * Inside the VFS only (kernel/fs/vfs.c and the file systems it serves): all
 * of it is used with the tree locked. Everybody else calls kernel/fs/vfs.h.
 */
#ifndef AUREON_KERNEL_MOUNT_H
#define AUREON_KERNEL_MOUNT_H

#include "kernel/fs/vfs.h"

/*
 * A file system's operations. `path` is the one inside it: "/" or "/a/b".
 * `node` is what hold() gave for an open file, NULL for the file at `path`.
 * Permissions were checked before; what a user may take up is checked here.
 */
struct vfs_ops {
    /* With the owner and the permission bits. */
    enum vfs_error (*stat)(void *fs, const char *path, struct vfs_stat *stat);
    enum vfs_error (*list)(void *fs, const char *path, void *node, vfs_list_fn callback,
                           void *context);
    enum vfs_error (*read)(void *fs, const char *path, void *node, uint64_t offset, void *buffer,
                           size_t size, size_t *done);
    /* The operations below change something. NULL: it cannot be done here. */
    enum vfs_error (*write)(void *fs, const char *path, void *node, const void *data, size_t size,
                            bool append);
    enum vfs_error (*write_at)(void *fs, const char *path, void *node, uint32_t offset,
                               const void *data, uint32_t size);
    enum vfs_error (*mkdir)(void *fs, const char *path);
    enum vfs_error (*remove)(void *fs, const char *path);
    enum vfs_error (*set_owner)(void *fs, const char *path, uint32_t uid, uint16_t mode);

    /* Keep the file or directory at `path`, which is there, while it is open,
     * also when its name goes. NULL: it goes with its name. One that holds must
     * not be unmounted while files are open on it. */
    void *(*hold)(void *fs, const char *path);
    void (*release)(void *fs, void *node);

    /* For files whose contents are made when they are read, in place of read()
     * and write_at(): all of it, kmalloc()ed. It and write() are called with the
     * tree not locked, as they may use the VFS or wait, so such a file system
     * is never unmounted. Its stat() says 0 for the size. */
    enum vfs_error (*make)(void *fs, const char *path, void **data, size_t *size);

    /* For a disk. */
    void (*usage)(void *fs, char label[12], uint64_t *total, uint64_t *free);
    enum vfs_error (*check)(void *fs, bool fix, struct fat_check *report, fat_problem_fn problem,
                            void *context); /* NULL: it has none */
    bool any_case;                          /* "A" and "a" are one name */
};

struct vfs_mount {
    const char *path; /* canonical; stays valid. NULL: not in use */
    const struct vfs_ops *ops;
    void *fs;
    const char *type;    /* "FAT32" */
    bool writable;       /* as it was when it was mounted */
    const char *warning; /* what is wrong with it, or NULL */
};

#define MOUNT_MAX 8

/* Add a mount; it stays where it is until it is removed. False if something is
 * mounted at its path already, or the table is full. */
bool mount_add(const struct vfs_mount *mount);
void mount_remove(const char *path);

/* What is mounted at exactly `path`; NULL if nothing is. */
const struct vfs_mount *mount_at(const char *path);

/* The mount that `path` is on, the innermost one, and the path inside it (a
 * part of `path`, or "/"). NULL if not even "/" is mounted. */
const struct vfs_mount *mount_find(const char *path, const char **inside);

/* Whether something is mounted at `path` or below it. */
bool mount_covers(const char *path);

/* ---- The file systems ------------------------------------------------------ */

/* The tree in memory, with what is in it at the start. False: out of memory. */
bool vfs_ram_init(struct vfs_mount *mount);

/* /proc and /dev. */
extern const struct vfs_mount vfs_proc_mount, vfs_dev_mount;

/* The disk: find its file system and fill in all but the path. Anything that
 * was mounted from it must be gone from the table. */
enum vfs_error vfs_disk_open(struct vfs_mount *mount);
enum vfs_error vfs_disk_format(const char *label);

#endif /* AUREON_KERNEL_MOUNT_H */
