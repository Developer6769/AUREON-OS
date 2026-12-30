/*
 * kernel/fs/vfs_made.c - /proc and /dev as file systems: one directory each,
 * of files whose contents are made when they are read. See mount.h.
 */
#include "kernel/fs/devfs.h"
#include "kernel/fs/mount.h"
#include "kernel/fs/procfs.h"
#include "lib/string.h"

struct made_files {
    uint16_t mode; /* of every file; all are root's */
    size_t (*count)(void);
    const char *(*name)(size_t i);
    bool (*exists)(const char *name);
    bool (*read)(const char *name, char **data, size_t *size);
};

static bool is_top(const char *path)
{
    return path[1] == '\0';
}

static enum vfs_error made_stat(void *fs, const char *path, struct vfs_stat *stat)
{
    const struct made_files *files = fs;
    if (!is_top(path) && !files->exists(path + 1)) {
        return VFS_NOT_FOUND;
    }
    *stat = (struct vfs_stat){.directory = is_top(path), .mode = is_top(path) ? 0755 : files->mode};
    return VFS_OK;
}

static enum vfs_error made_list(void *fs, const char *path, void *node, vfs_list_fn callback,
                                void *context)
{
    const struct made_files *files = fs;
    (void)node;
    if (!is_top(path)) {
        return files->exists(path + 1) ? VFS_NOT_DIRECTORY : VFS_NOT_FOUND;
    }
    for (size_t i = 0; i < files->count(); i++) {
        callback(context, files->name(i), false, 0); /* sizes vary: 0 */
    }
    return VFS_OK;
}

static enum vfs_error made_make(void *fs, const char *path, void **data, size_t *size)
{
    const struct made_files *files = fs;
    char *bytes;
    if (is_top(path)) {
        return VFS_IS_DIRECTORY;
    }
    if (!files->read(path + 1, &bytes, size)) {
        return files->exists(path + 1) ? VFS_NO_MEMORY : VFS_NOT_FOUND;
    }
    *data = bytes;
    return VFS_OK;
}

static enum vfs_error dev_write(void *fs, const char *path, void *node, const void *data,
                                size_t size, bool append)
{
    (void)fs, (void)node, (void)append;
    if (is_top(path)) {
        return VFS_IS_DIRECTORY;
    }
    return devfs_write(path + 1, data, size) ? VFS_OK : VFS_NOT_FOUND;
}

static struct made_files proc = {0444, procfs_count, procfs_name, procfs_exists, procfs_read};
static struct made_files dev = {0666, devfs_count, devfs_name, devfs_exists, devfs_read};

static const struct vfs_ops proc_ops = {.stat = made_stat, .list = made_list, .make = made_make};
static const struct vfs_ops dev_ops = {
    .stat = made_stat, .list = made_list, .make = made_make, .write = dev_write};

const struct vfs_mount vfs_proc_mount = {
    .path = PROCFS_PATH, .ops = &proc_ops, .fs = &proc, .type = "procfs"};
const struct vfs_mount vfs_dev_mount = {
    .path = DEVFS_PATH, .ops = &dev_ops, .fs = &dev, .type = "devfs", .writable = true};
