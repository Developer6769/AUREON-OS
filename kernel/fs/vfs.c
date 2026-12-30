/*
 * kernel/fs/vfs.c - One tree over the mounted file systems: finding the one a
 * path is on, permissions and open files. See vfs.h, and mount.h for what a
 * file system provides.
 */
#include "kernel/fs/vfs.h"

#include "kernel/fs/mount.h"
#include "kernel/process/process.h"
#include "kernel/sched/sched.h"
#include "kernel/ui/console.h"
#include "lib/format.h"
#include "lib/fs/path.h"
#include "lib/string.h"
#include "mm/kheap.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

static struct mutex tree_mutex = MUTEX_INIT("vfs"); /* the mounts, and all in them */
static struct vfs_file *open_files;                 /* under tree_mutex */

/* ---- Taking turns -------------------------------------------------------- */

static void lock(void)
{
    mutex_lock(&tree_mutex);
}

static enum vfs_error unlock(enum vfs_error result)
{
    mutex_unlock(&tree_mutex); /* may end a killed thread: it holds nothing now */
    return result;
}

/* A path, on the file system it is on. */
struct place {
    const struct vfs_mount *mount;
    const char *path; /* inside it */
};

/* Lock the tree and find `path` in it. False, not locked, if there is no tree. */
static bool enter(const char *path, struct place *at)
{
    lock();
    at->mount = mount_find(path, &at->path);
    if (at->mount == NULL) {
        unlock(VFS_OK);
    }
    return at->mount != NULL;
}

/* ---- Errors -------------------------------------------------------------- */

const char *vfs_error_name(enum vfs_error error)
{
    switch (error) {
    case VFS_OK:
        return "no error";
    case VFS_NOT_FOUND:
        return "no such file or directory";
    case VFS_EXISTS:
        return "already exists";
    case VFS_NOT_DIRECTORY:
        return "not a directory";
    case VFS_IS_DIRECTORY:
        return "is a directory";
    case VFS_NOT_EMPTY:
        return "directory not empty";
    case VFS_BAD_NAME:
        return "invalid name";
    case VFS_NO_MEMORY:
        return "out of memory";
    case VFS_TOO_BIG:
        return "file too large";
    case VFS_BUSY:
        return "in use";
    case VFS_IO_ERROR:
        return "disk error";
    case VFS_FULL:
        return "no space left";
    case VFS_DAMAGED:
        return "filesystem damaged";
    case VFS_NO_DISK:
        return "no disk";
    case VFS_NOT_FAT:
        return "no FAT filesystem on the disk";
    case VFS_DISK_TOO_SMALL:
        return "disk too small for FAT32";
    case VFS_READ_ONLY:
        return "read-only";
    case VFS_DENIED:
        return "not allowed";
    case VFS_NO_OWNERS:
        return "permissions are fixed here";
    }
    return "unknown error";
}

/* ---- Mounting -------------------------------------------------------------- */

void vfs_init(void)
{
    struct vfs_mount root;
    if (!vfs_ram_init(&root)) {
        console_write("[fs] out of memory; no filesystem\n");
        return;
    }
    mount_add(&root);
    mount_add(&vfs_proc_mount);
    mount_add(&vfs_dev_mount);
}

static bool same_path(const char *a, const char *b, bool any_case)
{
    for (;; a++, b++) {
        const bool letter = any_case && (*a | 32) >= 'a' && (*a | 32) <= 'z';
        if (*a != *b && !(letter && (*a | 32) == (*b | 32))) {
            return false;
        }
        if (*a == '\0') {
            return true;
        }
    }
}

/* What is open at `path` on `mount` (NULL: anywhere on it) is no more, unless
 * it is held: a later file there is another one. The tree is locked. */
static void files_gone(const struct vfs_mount *mount, const char *path)
{
    for (struct vfs_file *f = open_files; f != NULL; f = f->next) {
        if (f->mount == mount && f->node == NULL &&
            (path == NULL || same_path(f->inside, path, mount->ops->any_case))) {
            f->gone = true;
        }
    }
}

/* Take what is at /disk away; false if nothing is. The tree is locked. */
static bool detach_disk(void)
{
    const struct vfs_mount *disk = mount_at(VFS_DISK_PATH);
    if (disk == NULL) {
        return false;
    }
    files_gone(disk, NULL);
    mount_remove(VFS_DISK_PATH);
    return true;
}

static void log_mount(const struct vfs_mount *disk)
{
    char label[12];
    uint64_t total, free;
    char number[FORMAT_DEC_U64_BUFFER_SIZE];
    if (!vfs_disk_usage(label, &total, &free)) {
        return; /* unmounted meanwhile: nothing to report */
    }
    console_write("[fs] " VFS_DISK_PATH ": ");
    console_write(disk->type);
    console_write(" volume \"");
    console_write(label);
    console_write("\", ");
    format_dec_u64(number, sizeof number, total / 1024 / 1024);
    console_write(number);
    console_write(" MiB, ");
    format_dec_u64(number, sizeof number, free / 1024 / 1024);
    console_write(number);
    console_write(" MiB free\n");
    if (disk->warning != NULL) {
        console_write("[fs] " VFS_DISK_PATH ": ");
        console_write(disk->warning);
        console_putc('\n');
    }
}

enum vfs_error vfs_mount_disk(void)
{
    struct vfs_mount disk;
    struct place root;
    if (!enter("/", &root)) {
        return VFS_NO_MEMORY;
    }
    (void)detach_disk();
    enum vfs_error error = vfs_disk_open(&disk);
    disk.path = VFS_DISK_PATH;
    if (error == VFS_OK && !mount_add(&disk)) {
        error = VFS_NO_MEMORY;
    }
    unlock(VFS_OK);
    if (error == VFS_OK) {
        log_mount(&disk);
    } else if (error != VFS_NO_DISK) {
        console_write("[fs] " VFS_DISK_PATH ": ");
        console_write(vfs_error_name(error));
        console_write(error == VFS_NOT_FAT ? " (type 'format disk' to make one)\n" : "\n");
    }
    return error;
}

enum vfs_error vfs_unmount_disk(void)
{
    lock();
    return unlock(detach_disk() ? VFS_OK : VFS_NO_DISK);
}

enum vfs_error vfs_check_disk(bool fix, struct fat_check *report, fat_problem_fn problem,
                              void *context)
{
    lock();
    const struct vfs_mount *disk = mount_at(VFS_DISK_PATH);
    if (disk == NULL) {
        return unlock(VFS_NO_DISK);
    }
    return unlock(disk->ops->check == NULL
                      ? VFS_NOT_FAT
                      : disk->ops->check(disk->fs, fix, report, problem, context));
}

enum vfs_error vfs_format_disk(const char *label)
{
    lock();
    (void)detach_disk();
    const enum vfs_error error = unlock(vfs_disk_format(label));
    return error == VFS_OK ? vfs_mount_disk() : error;
}

const char *vfs_disk_type(void)
{
    lock();
    const struct vfs_mount *disk = mount_at(VFS_DISK_PATH);
    const char *type = disk != NULL ? disk->type : "";
    unlock(VFS_OK);
    return type;
}

bool vfs_disk_keeps_files(void)
{
    lock();
    const struct vfs_mount *disk = mount_at(VFS_DISK_PATH);
    const bool writable = disk != NULL && disk->writable;
    unlock(VFS_OK);
    return writable;
}

bool vfs_disk_usage(char label[12], uint64_t *total, uint64_t *free)
{
    lock();
    const struct vfs_mount *disk = mount_at(VFS_DISK_PATH);
    if (disk != NULL) {
        disk->ops->usage(disk->fs, label, total, free);
    }
    unlock(VFS_OK);
    return disk != NULL;
}

/* ---- Permissions ----------------------------------------------------------- */

/* The owner and the bits of what is at `path`; false if nothing is. The tree is
 * locked. */
static bool owner_of(const char *path, struct vfs_stat *owner)
{
    const char *inside;
    const struct vfs_mount *mount = mount_find(path, &inside);
    return mount->ops->stat(mount->fs, inside, owner) == VFS_OK;
}

static bool allows(const struct vfs_stat *owner, uint32_t uid, unsigned int want)
{
    const unsigned int bits = uid == owner->uid ? owner->mode >> 6 : owner->mode;
    return (bits & want) == want;
}

/* The user whose permissions count: for a root program that gave up root's
 * files, one that owns nothing. */
static uint32_t permission_uid(void)
{
    const uint32_t uid = sched_current_uid();
    return uid == 0 && process_denied(PROCESS_DENY_ROOT) ? UINT32_MAX : uid;
}

/* What permit() is asked for, besides VFS_READ and the others. */
#define ADD_ENTRY    8u
#define REMOVE_ENTRY 16u

/*
 * Whether the calling thread's user may do `want` with `path`. Writing to a
 * path where nothing is needs what ADD_ENTRY does. VFS_OK also where
 * something on the way is missing: the operation then says so itself. The
 * tree is locked, and stays so until the operation is done.
 */
static enum vfs_error permit(const char *path, unsigned int want)
{
    const uint32_t uid = permission_uid();
    if (uid == 0) {
        return VFS_OK;
    }
    struct vfs_stat above = {.mode = 0}, owner;
    if (strcmp(path, "/") != 0) {
        char prefix[PATH_MAX_LENGTH + 1];
        for (size_t i = 0; path[i] != '\0'; i++) {
            if (i > PATH_MAX_LENGTH - 1) {
                return VFS_DENIED;
            }
            if (path[i] == '/') {
                prefix[i == 0 ? 1 : i] = '\0';
                prefix[0] = '/';
                if (!owner_of(prefix, &above)) {
                    return VFS_OK;
                }
                if (!allows(&above, uid, VFS_SEARCH)) {
                    return VFS_DENIED;
                }
            }
            prefix[i] = path[i];
        }
    }
    const bool exists = owner_of(path, &owner);
    const char *inside;
    if (!exists && mount_find(path, &inside)->ops->make != NULL) {
        return VFS_OK; /* nothing can be made there, whoever asks */
    }
    if (want == REMOVE_ENTRY) {
        if (!exists) {
            return VFS_OK;
        }
        const bool sticky = (above.mode & VFS_STICKY) != 0;
        return allows(&above, uid, VFS_WRITE) && (!sticky || uid == owner.uid || uid == above.uid)
                   ? VFS_OK
                   : VFS_DENIED;
    }
    if (want == ADD_ENTRY || (want == VFS_WRITE && !exists)) {
        return exists || allows(&above, uid, VFS_WRITE) ? VFS_OK : VFS_DENIED;
    }
    return !exists || allows(&owner, uid, want) ? VFS_OK : VFS_DENIED;
}

enum vfs_error vfs_access(const char *path, unsigned int want)
{
    struct place at;
    struct vfs_stat owner;
    if (!enter(path, &at)) {
        return VFS_NO_MEMORY;
    }
    const enum vfs_error denied = permit(path, want);
    if (denied != VFS_OK) {
        return unlock(denied);
    }
    return unlock(owner_of(path, &owner) ? VFS_OK : VFS_NOT_FOUND);
}

/* Set the owner (if `uid` is not NULL) and the permission bits (if `mode` is
 * not) of `path`. The bits are its owner's to set, the owner root's. */
static enum vfs_error set_owner(const char *path, const uint32_t *uid, const uint16_t *mode)
{
    struct place at;
    struct vfs_stat owner;
    if (!enter(path, &at)) {
        return VFS_NO_MEMORY;
    }
    const enum vfs_error denied = permit(path, 0);
    if (denied != VFS_OK) {
        return unlock(denied);
    }
    if (at.mount->ops->set_owner == NULL) {
        return unlock(VFS_NO_OWNERS);
    }
    if (!owner_of(path, &owner)) {
        return unlock(VFS_NOT_FOUND);
    }
    const uint32_t caller = permission_uid();
    if (caller != 0 && (uid != NULL || caller != owner.uid)) {
        return unlock(VFS_DENIED);
    }
    return unlock(at.mount->ops->set_owner(at.mount->fs, at.path, uid != NULL ? *uid : owner.uid,
                                           mode != NULL ? *mode & 07777 : owner.mode));
}

enum vfs_error vfs_chmod(const char *path, uint16_t mode)
{
    return set_owner(path, NULL, &mode);
}

enum vfs_error vfs_chown(const char *path, uint32_t uid)
{
    return sched_current_uid() != 0 ? VFS_DENIED : set_owner(path, &uid, NULL);
}

/* ---- Files and directories ------------------------------------------------- */

enum vfs_error vfs_stat(const char *path, struct vfs_stat *stat)
{
    struct place at;
    *stat = (struct vfs_stat){.size = 0};
    if (!enter(path, &at)) {
        return VFS_NO_MEMORY;
    }
    enum vfs_error error = permit(path, 0);
    if (error == VFS_OK) {
        error = at.mount->ops->stat(at.mount->fs, at.path, stat);
    }
    const bool made = at.mount->ops->make != NULL; /* then it stays mounted */
    unlock(VFS_OK);
    if (error == VFS_OK && made && !stat->directory) {
        void *data;
        size_t size;
        error = at.mount->ops->make(at.mount->fs, at.path, &data, &size);
        if (error == VFS_OK) {
            stat->size = size;
            kfree(data);
        }
    }
    return error;
}

enum vfs_error vfs_list(const char *path, vfs_list_fn callback, void *context)
{
    struct place at;
    if (!enter(path, &at)) {
        return VFS_NO_MEMORY;
    }
    const enum vfs_error denied = permit(path, VFS_READ);
    return unlock(denied != VFS_OK
                      ? denied
                      : at.mount->ops->list(at.mount->fs, at.path, NULL, callback, context));
}

/* vfs_read_all(); the tree is locked. */
static enum vfs_error read_all_locked(const struct place *at, void **data, size_t *size)
{
    struct vfs_stat st;
    enum vfs_error error = at->mount->ops->stat(at->mount->fs, at->path, &st);
    if (error != VFS_OK || st.directory) {
        return error != VFS_OK ? error : VFS_IS_DIRECTORY;
    }
    if (st.size > VFS_READ_MAX) {
        return VFS_TOO_BIG;
    }
    if (st.size == 0) {
        return VFS_OK;
    }
    void *buffer = kmalloc((size_t)st.size);
    if (buffer == NULL) {
        return VFS_NO_MEMORY;
    }
    size_t done = 0;
    error = at->mount->ops->read(at->mount->fs, at->path, NULL, 0, buffer, (size_t)st.size, &done);
    if (error != VFS_OK) {
        kfree(buffer);
        return error;
    }
    *data = buffer;
    *size = done;
    return VFS_OK;
}

enum vfs_error vfs_read_all(const char *path, void **data, size_t *size)
{
    struct place at;
    *data = NULL;
    *size = 0;
    if (!enter(path, &at)) {
        return VFS_NO_MEMORY;
    }
    const enum vfs_error denied = permit(path, VFS_READ);
    if (denied != VFS_OK) {
        return unlock(denied);
    }
    if (at.mount->ops->make != NULL) {
        unlock(VFS_OK);
        return at.mount->ops->make(at.mount->fs, at.path, data, size);
    }
    return unlock(read_all_locked(&at, data, size));
}

/* A part of a file that is made when it is read: they are small, so made whole.
 * The tree is not locked. */
static enum vfs_error read_made(const struct vfs_mount *mount, const char *inside, uint64_t offset,
                                void *buffer, size_t size, size_t *done)
{
    void *data;
    size_t length;
    const enum vfs_error error = mount->ops->make(mount->fs, inside, &data, &length);
    if (error != VFS_OK) {
        return error;
    }
    if (offset < length) {
        const size_t n = length - offset < size ? (size_t)(length - offset) : size;
        memcpy(buffer, (const uint8_t *)data + offset, n);
        *done = n;
    }
    kfree(data);
    return VFS_OK;
}

enum vfs_error vfs_read(const char *path, uint64_t offset, void *buffer, size_t size, size_t *done)
{
    struct place at;
    *done = 0;
    if (!enter(path, &at)) {
        return VFS_NO_MEMORY;
    }
    const enum vfs_error denied = permit(path, VFS_READ);
    if (denied != VFS_OK) {
        return unlock(denied);
    }
    if (at.mount->ops->make != NULL) {
        unlock(VFS_OK);
        return read_made(at.mount, at.path, offset, buffer, size, done);
    }
    return unlock(at.mount->ops->read(at.mount->fs, at.path, NULL, offset, buffer, size, done));
}

enum vfs_error vfs_write(const char *path, const void *data, size_t size, bool append)
{
    struct place at;
    if (!enter(path, &at)) {
        return VFS_NO_MEMORY;
    }
    const struct vfs_ops *ops = at.mount->ops;
    const enum vfs_error denied = ops->write == NULL ? VFS_READ_ONLY : permit(path, VFS_WRITE);
    if (denied != VFS_OK) {
        return unlock(denied);
    }
    if (ops->make != NULL) {
        unlock(VFS_OK);
        return ops->write(at.mount->fs, at.path, NULL, data, size, append);
    }
    return unlock(ops->write(at.mount->fs, at.path, NULL, data, size, append));
}

enum vfs_error vfs_write_at(const char *path, uint64_t offset, const void *data, size_t size)
{
    struct place at;
    if (offset > VFS_WRITE_AT_MAX || size > VFS_WRITE_AT_MAX - offset) {
        return VFS_TOO_BIG;
    }
    if (!enter(path, &at)) {
        return VFS_NO_MEMORY;
    }
    if (at.mount->ops->write_at == NULL) {
        unlock(VFS_OK);
        return vfs_write(path, data, size, false); /* /proc refuses; a device has no offset */
    }
    const enum vfs_error denied = permit(path, VFS_WRITE);
    return unlock(denied != VFS_OK
                      ? denied
                      : at.mount->ops->write_at(at.mount->fs, at.path, NULL, (uint32_t)offset, data,
                                                (uint32_t)size));
}

enum vfs_error vfs_mkdir(const char *path)
{
    struct place at;
    if (!enter(path, &at)) {
        return VFS_NO_MEMORY;
    }
    const struct vfs_ops *ops = at.mount->ops;
    const enum vfs_error denied = ops->mkdir == NULL ? VFS_READ_ONLY : permit(path, ADD_ENTRY);
    return unlock(denied != VFS_OK ? denied : ops->mkdir(at.mount->fs, at.path));
}

enum vfs_error vfs_remove(const char *path, const char *cwd)
{
    struct place at;
    /* Not where the shell is, or above it. */
    if (path_within(cwd, path)) {
        return VFS_BUSY;
    }
    if (!enter(path, &at)) {
        return VFS_NO_MEMORY;
    }
    const struct vfs_ops *ops = at.mount->ops;
    enum vfs_error error;
    if (ops->remove == NULL) {
        error = mount_covers(path) ? VFS_BUSY : VFS_READ_ONLY;
    } else {
        error = permit(path, REMOVE_ENTRY);
        if (error == VFS_OK) {
            error = mount_covers(path) ? VFS_BUSY : ops->remove(at.mount->fs, at.path);
        }
    }
    if (error == VFS_OK) {
        files_gone(at.mount, at.path);
    }
    return unlock(error);
}

/* ---- Open files ------------------------------------------------------------ */

/* vfs_open(), all of it in one turn: what is checked is what is opened. */
static enum vfs_error open_locked(struct vfs_file *file, enum vfs_open_mode mode)
{
    const struct vfs_ops *ops = file->mount->ops;
    void *fs = file->mount->fs;
    const bool writing = mode == VFS_OPEN_WRITE || mode == VFS_OPEN_APPEND;
    enum vfs_error error = permit(file->path, writing ? VFS_WRITE : VFS_READ);
    if (error != VFS_OK) {
        return error;
    }
    struct vfs_stat st;
    error = ops->stat(fs, file->inside, &st);
    if (error == VFS_OK && st.directory != (mode == VFS_OPEN_DIRECTORY)) {
        return st.directory ? VFS_IS_DIRECTORY : VFS_NOT_DIRECTORY;
    }
    if (ops->make != NULL) {
        return error == VFS_OK && writing && ops->write == NULL ? VFS_READ_ONLY : error;
    }
    if (mode == VFS_OPEN_WRITE ? error == VFS_OK || error == VFS_NOT_FOUND
                               : mode == VFS_OPEN_APPEND && error == VFS_NOT_FOUND) {
        error = ops->write(fs, file->inside, NULL, "", 0, false);
    }
    if (error == VFS_OK && ops->hold != NULL) {
        file->node = ops->hold(fs, file->inside);
    }
    return error;
}

enum vfs_error vfs_open(struct vfs_file *file, const char *path, enum vfs_open_mode mode)
{
    struct place at;
    *file = (struct vfs_file){.path = ""};
    if (!enter(path, &at)) {
        return VFS_NO_MEMORY;
    }
    memcpy(file->path, path, strlen(path) + 1);
    file->mount = mount_find(file->path, &file->inside);
    file->made = file->mount->ops->make != NULL;
    const enum vfs_error error = open_locked(file, mode);
    if (error == VFS_OK) {
        file->next = open_files;
        open_files = file;
    } else {
        file->path[0] = '\0';
    }
    return unlock(error);
}

void vfs_close(struct vfs_file *file)
{
    lock();
    struct vfs_file **link = &open_files;
    while (*link != file) {
        link = &(*link)->next;
    }
    *link = file->next;
    if (file->node != NULL) {
        file->mount->ops->release(file->mount->fs, file->node);
    }
    unlock(VFS_OK);
}

enum vfs_error vfs_file_read(const struct vfs_file *file, uint64_t offset, void *buffer,
                             size_t size, size_t *done)
{
    *done = 0;
    if (file->made) {
        return read_made(file->mount, file->inside, offset, buffer, size, done);
    }
    lock();
    return unlock(file->gone ? VFS_NOT_FOUND
                             : file->mount->ops->read(file->mount->fs, file->inside, file->node,
                                                      offset, buffer, size, done));
}

enum vfs_error vfs_file_append(const struct vfs_file *file, const void *data, size_t size)
{
    if (file->made) {
        return vfs_write(file->path, data, size, true);
    }
    lock();
    return unlock(file->gone ? VFS_NOT_FOUND
                             : file->mount->ops->write(file->mount->fs, file->inside, file->node,
                                                       data, size, true));
}

enum vfs_error vfs_file_write_at(const struct vfs_file *file, uint64_t offset, const void *data,
                                 size_t size)
{
    if (file->made) {
        return vfs_write_at(file->path, offset, data, size);
    }
    if (offset > VFS_WRITE_AT_MAX || size > VFS_WRITE_AT_MAX - offset) {
        return VFS_TOO_BIG;
    }
    lock();
    return unlock(file->gone ? VFS_NOT_FOUND
                             : file->mount->ops->write_at(file->mount->fs, file->inside, file->node,
                                                          (uint32_t)offset, data, (uint32_t)size));
}

enum vfs_error vfs_file_list(const struct vfs_file *file, vfs_list_fn callback, void *context)
{
    lock();
    return unlock(file->gone ? VFS_NOT_FOUND
                             : file->mount->ops->list(file->mount->fs, file->inside, file->node,
                                                      callback, context));
}
