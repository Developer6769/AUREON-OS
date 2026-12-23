/*
 * kernel/vfs.c - One tree over the RAM filesystem and the disk. See vfs.h.
 */
#include "kernel/vfs.h"

#include "arch/x86_64/cpu.h"
#include "kernel/block.h"
#include "kernel/console.h"
#include "kernel/devfs.h"
#include "kernel/procfs.h"
#include "kernel/programs.h"
#include "kernel/sched.h"
#include "kernel/version.h"
#include "lib/ext2.h"
#include "lib/fat.h"
#include "lib/format.h"
#include "lib/path.h"
#include "lib/ramfs.h"
#include "lib/string.h"
#include "mm/kheap.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

static struct ramfs memory_fs;
static bool memory_ready;
static struct fat_fs disk_fs;
static bool disk_mounted;
/* A disk without FAT that holds ext2 is mounted from it, read-only. */
static struct ext2_fs disk_ext2;
static bool disk_is_ext2;
static struct mutex tree_mutex = MUTEX_INIT("vfs");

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

/* ---- Errors -------------------------------------------------------------- */

static enum vfs_error from_ramfs(enum ramfs_error e)
{
    switch (e) {
    case RAMFS_OK:
        return VFS_OK;
    case RAMFS_NOT_FOUND:
        return VFS_NOT_FOUND;
    case RAMFS_EXISTS:
        return VFS_EXISTS;
    case RAMFS_NOT_DIRECTORY:
        return VFS_NOT_DIRECTORY;
    case RAMFS_IS_DIRECTORY:
        return VFS_IS_DIRECTORY;
    case RAMFS_NOT_EMPTY:
        return VFS_NOT_EMPTY;
    case RAMFS_BAD_NAME:
        return VFS_BAD_NAME;
    case RAMFS_NO_MEMORY:
        return VFS_NO_MEMORY;
    case RAMFS_TOO_BIG:
        return VFS_TOO_BIG;
    case RAMFS_BUSY:
        return VFS_BUSY;
    }
    return VFS_IO_ERROR;
}

static enum vfs_error from_fat(enum fat_result e)
{
    switch (e) {
    case FAT_OK:
        return VFS_OK;
    case FAT_IO_ERROR:
        return VFS_IO_ERROR;
    case FAT_NOT_FAT:
        return VFS_NOT_FAT;
    case FAT_TOO_SMALL:
        return VFS_DISK_TOO_SMALL;
    case FAT_NOT_FOUND:
        return VFS_NOT_FOUND;
    case FAT_EXISTS:
        return VFS_EXISTS;
    case FAT_NOT_DIRECTORY:
        return VFS_NOT_DIRECTORY;
    case FAT_IS_DIRECTORY:
        return VFS_IS_DIRECTORY;
    case FAT_NOT_EMPTY:
        return VFS_NOT_EMPTY;
    case FAT_BAD_NAME:
        return VFS_BAD_NAME;
    case FAT_FULL:
        return VFS_FULL;
    case FAT_CORRUPT:
        return VFS_DAMAGED;
    }
    return VFS_IO_ERROR;
}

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
        return "disk full";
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
    }
    return "unknown error";
}

/* ---- Setup ----------------------------------------------------------------- */

void vfs_init(void)
{
    static const char readme[] =
        "Welcome to " AUREON_NAME ".\n"
        "This filesystem lives in memory: what you write is gone after a reboot.\n"
        "Try: ls, cd, mkdir, edit, cat, rm. Type 'help' for every command.\n";
    if (ramfs_init(&memory_fs, kmalloc, kfree) != RAMFS_OK) {
        console_write("[fs] out of memory; no filesystem\n");
        return;
    }
    struct ramfs_node *file;
    ramfs_mkdir(&memory_fs, memory_fs.root, "home");
    ramfs_mkdir(&memory_fs, memory_fs.root, "tmp");
    ramfs_mkdir(&memory_fs, memory_fs.root, "disk");
    ramfs_mkdir(&memory_fs, memory_fs.root, "proc"); /* served by procfs.c */
    ramfs_mkdir(&memory_fs, memory_fs.root, "dev");  /* served by devfs.c */
    if (ramfs_create(&memory_fs, memory_fs.root, "readme.txt", &file) == RAMFS_OK) {
        ramfs_write(&memory_fs, file, readme, sizeof readme - 1, false);
    }
    /* The user programs built into the kernel: init in /sbin, the rest in
     * /bin. */
    ramfs_mkdir(&memory_fs, memory_fs.root, "bin");
    ramfs_mkdir(&memory_fs, memory_fs.root, "sbin");
    struct ramfs_node *bin = ramfs_lookup(&memory_fs, memory_fs.root, "bin", NULL);
    struct ramfs_node *sbin = ramfs_lookup(&memory_fs, memory_fs.root, "sbin", NULL);
    for (size_t i = 0; bin != NULL && sbin != NULL && i < program_count; i++) {
        struct ramfs_node *dir = strcmp(programs[i].name, "init") == 0 ? sbin : bin;
        if (ramfs_create(&memory_fs, dir, programs[i].name, &file) == RAMFS_OK) {
            ramfs_write(&memory_fs, file, programs[i].start,
                        (size_t)(programs[i].end - programs[i].start), false);
        }
    }
    memory_ready = true;
}

/* The disk is the first block device a driver registered
 * (docs/BLOCK_LAYER.md); the file systems reach it through these. */
static bool disk_read(void *context, uint64_t lba, uint32_t count, void *buffer)
{
    return block_read(context, lba, count, buffer);
}

static enum vfs_error from_ext2(enum ext2_result e)
{
    switch (e) {
    case EXT2_OK:
        return VFS_OK;
    case EXT2_IO_ERROR:
        return VFS_IO_ERROR;
    case EXT2_NOT_EXT2:
        return VFS_NOT_FAT;
    case EXT2_UNSUPPORTED:
        return VFS_READ_ONLY; /* a link or a device file */
    case EXT2_NOT_FOUND:
        return VFS_NOT_FOUND;
    case EXT2_NOT_DIRECTORY:
        return VFS_NOT_DIRECTORY;
    case EXT2_IS_DIRECTORY:
        return VFS_IS_DIRECTORY;
    case EXT2_CORRUPT:
        return VFS_DAMAGED;
    }
    return VFS_IO_ERROR;
}

static bool disk_write(void *context, uint64_t lba, uint32_t count, const void *buffer)
{
    return block_write(context, lba, count, buffer);
}

static bool disk_flush(void *context)
{
    return block_flush(context);
}

static bool disk_device(struct fat_device *device)
{
    struct block_device *disk = (struct block_device *)(uintptr_t)block_at(0);
    if (disk == NULL) {
        return false;
    }
    *device = (struct fat_device){disk, disk_read, disk_write, disk->sectors, disk_flush};
    return true;
}

static void log_mount(void)
{
    char label[12];
    uint64_t total, free;
    char number[FORMAT_DEC_U64_BUFFER_SIZE];
    if (!vfs_disk_usage(label, &total, &free)) {
        return; /* unmounted meanwhile: nothing to report */
    }
    console_write("[fs] " VFS_DISK_PATH ": ");
    console_write(vfs_disk_type());
    console_write(" volume \"");
    console_write(label);
    console_write("\", ");
    format_dec_u64(number, sizeof number, total / 1024 / 1024);
    console_write(number);
    console_write(" MiB, ");
    format_dec_u64(number, sizeof number, free / 1024 / 1024);
    console_write(number);
    console_write(" MiB free\n");
    if (disk_is_ext2) {
        console_write("[fs] " VFS_DISK_PATH ": ext2 is mounted read-only\n");
    } else if (disk_fs.mounted_dirty) {
        console_write("[fs] " VFS_DISK_PATH ": not cleanly unmounted (a change was cut short); "
                      "run checkfs -f\n");
    }
}

enum vfs_error vfs_mount_disk(void)
{
    struct fat_device device;
    if (!disk_device(&device)) {
        return VFS_NO_DISK;
    }
    lock();
    disk_mounted = false;
    const enum fat_result r = fat_mount(&disk_fs, &device);
    disk_is_ext2 = false;
    if (r == FAT_NOT_FAT) {
        const struct ext2_device ext2 = {device.context, disk_read, device.sectors};
        disk_is_ext2 = ext2_mount(&disk_ext2, &ext2) == EXT2_OK;
    }
    disk_mounted = r == FAT_OK || disk_is_ext2;
    unlock(VFS_OK);
    if (!disk_mounted) {
        console_write("[fs] " VFS_DISK_PATH ": ");
        console_write(vfs_error_name(from_fat(r)));
        console_write(r == FAT_NOT_FAT ? " (type 'format disk' to make one)\n" : "\n");
        return from_fat(r);
    }
    log_mount();
    return VFS_OK;
}

enum vfs_error vfs_unmount_disk(void)
{
    lock();
    if (!disk_mounted) {
        return unlock(VFS_NO_DISK);
    }
    disk_mounted = false;
    return unlock(VFS_OK);
}

enum vfs_error vfs_check_disk(bool fix, struct fat_check *report, fat_problem_fn problem,
                              void *context)
{
    lock();
    if (!disk_mounted) {
        return unlock(VFS_NO_DISK);
    }
    if (disk_is_ext2) {
        return unlock(VFS_NOT_FAT);
    }
    void *memory = kmalloc(fat_check_memory(&disk_fs));
    if (memory == NULL) {
        return unlock(VFS_NO_MEMORY);
    }
    const enum fat_result r = fat_check(&disk_fs, memory, fix, report, problem, context);
    kfree(memory);
    return unlock(from_fat(r));
}

enum vfs_error vfs_format_disk(const char *label)
{
    struct fat_device device;
    if (!disk_device(&device)) {
        return VFS_NO_DISK;
    }
    lock();
    disk_mounted = false;
    const enum fat_result r = fat_format(&device, label);
    unlock(VFS_OK);
    if (r != FAT_OK) {
        return from_fat(r);
    }
    return vfs_mount_disk();
}

const char *vfs_disk_type(void)
{
    if (!disk_mounted) {
        return "";
    }
    if (disk_is_ext2) {
        return "ext2";
    }
    return disk_fs.type == 12 ? "FAT12" : disk_fs.type == 16 ? "FAT16" : "FAT32";
}

bool vfs_disk_usage(char label[12], uint64_t *total, uint64_t *free)
{
    lock();
    if (!disk_mounted) {
        unlock(VFS_OK);
        return false;
    }
    if (disk_is_ext2) {
        for (int i = 0; i < 11; i++) {
            label[i] = disk_ext2.label[i];
        }
        label[11] = '\0';
        *total = (uint64_t)disk_ext2.blocks_count * disk_ext2.block_size;
        *free = (uint64_t)disk_ext2.free_blocks * disk_ext2.block_size;
        unlock(VFS_OK);
        return true;
    }
    uint32_t free_clusters = 0;
    fat_free_clusters(&disk_fs, &free_clusters);
    for (int i = 0; i < 12; i++) {
        label[i] = disk_fs.label[i];
    }
    *total = (uint64_t)disk_fs.cluster_count * fat_cluster_bytes(&disk_fs);
    *free = (uint64_t)free_clusters * fat_cluster_bytes(&disk_fs);
    unlock(VFS_OK);
    return true;
}

size_t vfs_memory_bytes(void)
{
    return memory_fs.data_bytes;
}

/* ---- Routing --------------------------------------------------------------- */

/* The path inside the disk's filesystem, if `path` is on the mounted disk:
 * "" for /disk itself. */
static const char *on_disk(const char *path)
{
    if (!disk_mounted || !path_within(path, VFS_DISK_PATH)) {
        return NULL;
    }
    return path + sizeof VFS_DISK_PATH - 1;
}

/* For a path inside /proc, its name there ("meminfo"); otherwise NULL.
 * /proc itself is a directory in memory. */
static const char *in_proc(const char *path)
{
    if (!path_within(path, PROCFS_PATH) || strcmp(path, PROCFS_PATH) == 0) {
        return NULL;
    }
    return path + sizeof PROCFS_PATH; /* past "/proc/" */
}

/* The same for /dev. */
static const char *in_dev(const char *path)
{
    if (!path_within(path, DEVFS_PATH) || strcmp(path, DEVFS_PATH) == 0) {
        return NULL;
    }
    return path + sizeof DEVFS_PATH;
}

enum vfs_error vfs_stat(const char *path, struct vfs_stat *stat)
{
    if (!memory_ready) {
        return VFS_NO_MEMORY;
    }
    const char *proc = in_proc(path);
    const char *dev = in_dev(path);
    if (proc != NULL || dev != NULL) {
        char *data;
        size_t size;
        const bool read =
            proc != NULL ? procfs_read(proc, &data, &size) : devfs_read(dev, &data, &size);
        if (!read) {
            const bool exists = proc != NULL ? procfs_exists(proc) : devfs_exists(dev);
            return exists ? VFS_NO_MEMORY : VFS_NOT_FOUND;
        }
        kfree(data);
        stat->directory = false;
        stat->size = size;
        return VFS_OK;
    }
    lock();
    const char *disk_path = on_disk(path);
    if (disk_path != NULL && disk_is_ext2) {
        struct ext2_stat st;
        const enum ext2_result r = ext2_stat(&disk_ext2, *disk_path ? disk_path : "/", &st);
        stat->directory = st.directory;
        stat->size = (size_t)st.size;
        return unlock(from_ext2(r));
    }
    if (disk_path != NULL) {
        struct fat_stat st;
        const enum fat_result r = fat_stat(&disk_fs, disk_path, &st);
        stat->directory = st.directory;
        stat->size = st.size;
        return unlock(from_fat(r));
    }
    enum ramfs_error e;
    const struct ramfs_node *node = ramfs_lookup(&memory_fs, memory_fs.root, path, &e);
    if (node != NULL) {
        stat->directory = node->type == RAMFS_DIRECTORY;
        stat->size = node->size;
    }
    return unlock(from_ramfs(e));
}

struct list_forward {
    vfs_list_fn callback;
    void *context;
};

static void forward_ext2(void *context, const char *name, bool directory, uint64_t size)
{
    const struct list_forward *f = context;
    f->callback(f->context, name, directory, (size_t)size);
}

static void forward_fat(void *context, const char *name, bool directory, uint32_t size)
{
    const struct list_forward *f = context;
    f->callback(f->context, name, directory, size);
}

enum vfs_error vfs_list(const char *path, vfs_list_fn callback, void *context)
{
    if (!memory_ready) {
        return VFS_NO_MEMORY;
    }
    if (strcmp(path, PROCFS_PATH) == 0) {
        for (size_t i = 0; i < procfs_count(); i++) {
            callback(context, procfs_name(i), false, 0); /* sizes vary: 0 */
        }
        return VFS_OK;
    }
    if (strcmp(path, DEVFS_PATH) == 0) {
        for (size_t i = 0; i < devfs_count(); i++) {
            callback(context, devfs_name(i), false, 0);
        }
        return VFS_OK;
    }
    const char *proc = in_proc(path);
    if (proc != NULL) {
        return procfs_exists(proc) ? VFS_NOT_DIRECTORY : VFS_NOT_FOUND;
    }
    const char *dev = in_dev(path);
    if (dev != NULL) {
        return devfs_exists(dev) ? VFS_NOT_DIRECTORY : VFS_NOT_FOUND;
    }
    lock();
    const char *disk_path = on_disk(path);
    if (disk_path != NULL) {
        struct list_forward f = {callback, context};
        if (disk_is_ext2) {
            return unlock(
                from_ext2(ext2_list(&disk_ext2, *disk_path ? disk_path : "/", forward_ext2, &f)));
        }
        return unlock(from_fat(fat_list(&disk_fs, disk_path, forward_fat, &f)));
    }
    enum ramfs_error e;
    const struct ramfs_node *node = ramfs_lookup(&memory_fs, memory_fs.root, path, &e);
    if (node == NULL) {
        return unlock(from_ramfs(e));
    }
    if (node->type != RAMFS_DIRECTORY) {
        return unlock(VFS_NOT_DIRECTORY);
    }
    for (const struct ramfs_node *c = node->first_child; c != NULL; c = c->next_sibling) {
        callback(context, c->name, c->type == RAMFS_DIRECTORY, c->size);
    }
    return unlock(VFS_OK);
}

enum vfs_error vfs_read_all(const char *path, void **data, size_t *size)
{
    *data = NULL;
    *size = 0;
    if (!memory_ready) {
        return VFS_NO_MEMORY;
    }
    const char *proc = in_proc(path);
    if (proc != NULL) {
        char *text;
        if (!procfs_read(proc, &text, size)) {
            return procfs_exists(proc) ? VFS_NO_MEMORY : VFS_NOT_FOUND;
        }
        *data = text;
        return VFS_OK;
    }
    const char *dev = in_dev(path);
    if (dev != NULL) {
        char *bytes;
        if (!devfs_read(dev, &bytes, size)) {
            return devfs_exists(dev) ? VFS_NO_MEMORY : VFS_NOT_FOUND;
        }
        *data = bytes;
        return VFS_OK;
    }
    lock();
    const char *disk_path = on_disk(path);
    if (disk_path != NULL && disk_is_ext2) {
        struct ext2_stat st;
        enum ext2_result r = ext2_stat(&disk_ext2, disk_path, &st);
        if (r != EXT2_OK || st.directory) {
            return unlock(r != EXT2_OK ? from_ext2(r) : VFS_IS_DIRECTORY);
        }
        if (st.size > VFS_READ_MAX) {
            return unlock(VFS_TOO_BIG);
        }
        if (st.size == 0) {
            return unlock(VFS_OK);
        }
        uint8_t *buffer = kmalloc((size_t)st.size);
        if (buffer == NULL) {
            return unlock(VFS_NO_MEMORY);
        }
        uint32_t done;
        r = ext2_read(&disk_ext2, disk_path, 0, buffer, (uint32_t)st.size, &done);
        if (r != EXT2_OK) {
            kfree(buffer);
            return unlock(from_ext2(r));
        }
        *data = buffer;
        *size = done;
        return unlock(VFS_OK);
    }
    if (disk_path != NULL) {
        struct fat_stat st;
        enum fat_result r = fat_stat(&disk_fs, disk_path, &st);
        if (r != FAT_OK) {
            return unlock(from_fat(r));
        }
        if (st.directory) {
            return unlock(VFS_IS_DIRECTORY);
        }
        if (st.size > VFS_READ_MAX) {
            return unlock(VFS_TOO_BIG);
        }
        if (st.size == 0) {
            return unlock(VFS_OK);
        }
        uint8_t *buffer = kmalloc(st.size);
        if (buffer == NULL) {
            return unlock(VFS_NO_MEMORY);
        }
        uint32_t done;
        r = fat_read(&disk_fs, disk_path, 0, buffer, st.size, &done);
        if (r != FAT_OK) {
            kfree(buffer);
            return unlock(from_fat(r));
        }
        *data = buffer;
        *size = done;
        return unlock(VFS_OK);
    }
    enum ramfs_error e;
    const struct ramfs_node *node = ramfs_lookup(&memory_fs, memory_fs.root, path, &e);
    if (node == NULL) {
        return unlock(from_ramfs(e));
    }
    if (node->type != RAMFS_FILE) {
        return unlock(VFS_IS_DIRECTORY);
    }
    if (node->size > 0) {
        uint8_t *buffer = kmalloc(node->size);
        if (buffer == NULL) {
            return unlock(VFS_NO_MEMORY);
        }
        for (size_t i = 0; i < node->size; i++) {
            buffer[i] = node->data[i];
        }
        *data = buffer;
        *size = node->size;
    }
    return unlock(VFS_OK);
}

enum vfs_error vfs_read(const char *path, uint64_t offset, void *buffer, size_t size, size_t *done)
{
    *done = 0;
    if (!memory_ready) {
        return VFS_NO_MEMORY;
    }
    uint8_t *out = buffer;
    /* /proc and /dev files are made on each read, and small: read whole. */
    if (in_proc(path) != NULL || in_dev(path) != NULL) {
        void *data;
        size_t length;
        const enum vfs_error error = vfs_read_all(path, &data, &length);
        if (error != VFS_OK) {
            return error;
        }
        if (offset < length) {
            const size_t n = length - offset < size ? (size_t)(length - offset) : size;
            memcpy(out, (const uint8_t *)data + offset, n);
            *done = n;
        }
        kfree(data);
        return VFS_OK;
    }
    lock();
    const char *disk_path = on_disk(path);
    if (disk_path != NULL && disk_is_ext2) {
        uint32_t got;
        const uint32_t n = size < 0x40000000u ? (uint32_t)size : 0x40000000u;
        const enum ext2_result r = ext2_read(&disk_ext2, disk_path, offset, out, n, &got);
        *done = got;
        return unlock(from_ext2(r));
    }
    if (disk_path != NULL) {
        struct fat_stat st;
        enum fat_result r = fat_stat(&disk_fs, disk_path, &st);
        if (r != FAT_OK) {
            return unlock(from_fat(r));
        }
        if (st.directory) {
            return unlock(VFS_IS_DIRECTORY);
        }
        /* FAT sizes and offsets are 32-bit. */
        if (offset >= st.size || size == 0) {
            return unlock(VFS_OK);
        }
        const uint32_t n = size < st.size - offset ? (uint32_t)size : st.size - (uint32_t)offset;
        uint32_t got;
        r = fat_read(&disk_fs, disk_path, (uint32_t)offset, out, n, &got);
        *done = got;
        return unlock(from_fat(r));
    }
    enum ramfs_error e;
    const struct ramfs_node *node = ramfs_lookup(&memory_fs, memory_fs.root, path, &e);
    if (node == NULL) {
        return unlock(from_ramfs(e));
    }
    if (node->type != RAMFS_FILE) {
        return unlock(VFS_IS_DIRECTORY);
    }
    if (offset < node->size) {
        const size_t n = node->size - offset < size ? (size_t)(node->size - offset) : size;
        memcpy(out, node->data + offset, n);
        *done = n;
    }
    return unlock(VFS_OK);
}

enum vfs_error vfs_write(const char *path, const void *data, size_t size, bool append)
{
    if (!memory_ready) {
        return VFS_NO_MEMORY;
    }
    if (path_within(path, PROCFS_PATH)) {
        return VFS_READ_ONLY;
    }
    const char *dev = in_dev(path);
    if (dev != NULL) {
        return devfs_write(dev, data, size) ? VFS_OK : VFS_NOT_FOUND;
    }
    if (strcmp(path, DEVFS_PATH) == 0) {
        return VFS_IS_DIRECTORY;
    }
    lock();
    const char *disk_path = on_disk(path);
    if (disk_path != NULL && disk_is_ext2) {
        return unlock(VFS_READ_ONLY);
    }
    if (disk_path != NULL) {
        if (size > 0xffffffffu) {
            return unlock(VFS_TOO_BIG);
        }
        return unlock(from_fat(fat_write(&disk_fs, disk_path, data, (uint32_t)size, append)));
    }
    struct ramfs_node *file;
    enum ramfs_error e = ramfs_create(&memory_fs, memory_fs.root, path, &file);
    if (e == RAMFS_OK) {
        e = ramfs_write(&memory_fs, file, data, size, append);
    }
    return unlock(from_ramfs(e));
}

enum vfs_error vfs_write_at(const char *path, uint64_t offset, const void *data, size_t size)
{
    if (offset > VFS_WRITE_AT_MAX || size > VFS_WRITE_AT_MAX - offset) {
        return VFS_TOO_BIG;
    }
    if (memory_ready && !path_within(path, PROCFS_PATH) && !path_within(path, DEVFS_PATH)) {
        lock();
        if (on_disk(path) == NULL) {
            /* A file in memory: written in place, in one turn. */
            enum ramfs_error e;
            struct ramfs_node *file = ramfs_lookup(&memory_fs, memory_fs.root, path, &e);
            if (file != NULL) {
                e = ramfs_write_at(&memory_fs, file, (size_t)offset, data, size);
            }
            return unlock(from_ramfs(e));
        }
        mutex_unlock(&tree_mutex);
    }
    void *old;
    size_t old_size;
    enum vfs_error error = vfs_read_all(path, &old, &old_size);
    if (error != VFS_OK) {
        return error;
    }
    /* shortcut: on the disk and in /proc and /dev the whole file is read
     * and written again, O(file size) per write, and another write between
     * the two can be lost; give FAT a write at an offset when disk files
     * are written so. */
    const size_t end = (size_t)offset + size;
    const size_t new_size = end > old_size ? end : old_size;
    uint8_t *bytes = kzalloc(new_size == 0 ? 1 : new_size); /* a hole reads as zeros */
    if (bytes == NULL) {
        kfree(old);
        return VFS_NO_MEMORY;
    }
    if (old_size > 0) {
        memcpy(bytes, old, old_size);
    }
    kfree(old);
    if (size > 0) {
        memcpy(bytes + offset, data, size);
    }
    error = vfs_write(path, bytes, new_size, false);
    kfree(bytes);
    return error;
}

enum vfs_error vfs_mkdir(const char *path)
{
    if (!memory_ready) {
        return VFS_NO_MEMORY;
    }
    if (path_within(path, PROCFS_PATH) || path_within(path, DEVFS_PATH)) {
        return VFS_READ_ONLY;
    }
    lock();
    const char *disk_path = on_disk(path);
    if (disk_path != NULL && disk_is_ext2) {
        return unlock(VFS_READ_ONLY);
    }
    if (disk_path != NULL) {
        return unlock(from_fat(fat_mkdir(&disk_fs, disk_path)));
    }
    return unlock(from_ramfs(ramfs_mkdir(&memory_fs, memory_fs.root, path)));
}

enum vfs_error vfs_remove(const char *path, const char *cwd)
{
    if (!memory_ready) {
        return VFS_NO_MEMORY;
    }
    /* Not where the shell is, or above it; not the mount point. */
    if (path_within(cwd, path)) {
        return VFS_BUSY;
    }
    if (path_within(path, PROCFS_PATH) || path_within(path, DEVFS_PATH)) {
        return strcmp(path, PROCFS_PATH) == 0 || strcmp(path, DEVFS_PATH) == 0 ? VFS_BUSY
                                                                               : VFS_READ_ONLY;
    }
    lock();
    if (disk_mounted && path_within(VFS_DISK_PATH, path)) {
        return unlock(VFS_BUSY);
    }
    const char *disk_path = on_disk(path);
    if (disk_path != NULL && disk_is_ext2) {
        return unlock(VFS_READ_ONLY);
    }
    if (disk_path != NULL) {
        return unlock(from_fat(fat_remove(&disk_fs, disk_path)));
    }
    return unlock(from_ramfs(ramfs_remove(&memory_fs, memory_fs.root, path, memory_fs.root)));
}
