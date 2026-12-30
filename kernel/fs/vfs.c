/*
 * kernel/fs/vfs.c - One tree over the RAM filesystem and the disk. See vfs.h.
 */
#include "kernel/fs/vfs.h"

#include "arch/x86_64/cpu.h"
#include "drivers/rtc/rtc.h"
#include "kernel/fs/block.h"
#include "kernel/fs/devfs.h"
#include "kernel/fs/procfs.h"
#include "kernel/process/process.h"
#include "kernel/process/programs.h"
#include "kernel/process/users.h"
#include "kernel/sched/sched.h"
#include "kernel/ui/console.h"
#include "kernel/version.h"
#include "lib/format.h"
#include "lib/fs/ext2.h"
#include "lib/fs/fat.h"
#include "lib/fs/path.h"
#include "lib/fs/ramfs.h"
#include "lib/string.h"
#include "mm/kheap.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

static struct ramfs memory_fs;
static bool memory_ready;
static struct fat_fs disk_fs;
static bool disk_mounted;
/* A disk without FAT that holds ext2 is mounted from it. */
static struct ext2_fs disk_ext2;
static bool disk_is_ext2;
static bool disk_keeps_files; /* it could be written when it was mounted */
/* What one user's files in memory may take, root's excepted, and what each
 * file or directory counts as besides its bytes. */
#define USER_MEMORY_FILES_MAX (16u << 20)
#define USER_NODE_BYTES       1024u
/* What one user may take of the disk, root excepted: a half, by the home on
 * FAT, by what the user owns on ext2. At most `disk_used` clusters or blocks
 * are in use by `disk_used_uid`: each write adds what it may take, a removal
 * takes nothing off, and all is counted afresh when the limit is reached. 0:
 * nobody's is known. */
#define USER_DISK_SHARE 2u
static uint32_t disk_used_uid;
static uint64_t disk_used;
static struct mutex tree_mutex = MUTEX_INIT("vfs");
static struct vfs_file *open_files; /* under tree_mutex */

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
    struct ramfs_node *tmp = ramfs_lookup(&memory_fs, memory_fs.root, "tmp", NULL);
    if (tmp != NULL) {
        tmp->mode = VFS_STICKY | 0777;
    }
    ramfs_mkdir(&memory_fs, memory_fs.root, "run"); /* each user's own: kernel/process/users.c */
    struct ramfs_node *bin = ramfs_lookup(&memory_fs, memory_fs.root, "bin", NULL);
    struct ramfs_node *sbin = ramfs_lookup(&memory_fs, memory_fs.root, "sbin", NULL);
    for (size_t i = 0; bin != NULL && sbin != NULL && i < program_count; i++) {
        struct ramfs_node *dir = strcmp(programs[i].name, "init") == 0 ? sbin : bin;
        if (ramfs_create(&memory_fs, dir, programs[i].name, &file) == RAMFS_OK) {
            ramfs_write(&memory_fs, file, programs[i].start,
                        (size_t)(programs[i].end - programs[i].start), false);
            file->mode = 0755;
        }
    }
    memory_ready = true;
}

static bool same_disk_path(const char *a, const char *b)
{
    for (;; a++, b++) {
        const bool letter = !disk_is_ext2 && (*a | 32) >= 'a' && (*a | 32) <= 'z';
        if (*a != *b && !(letter && (*a | 32) == (*b | 32))) {
            return false; /* FAT finds a name in any case */
        }
        if (*a == '\0') {
            return true;
        }
    }
}

/* What is open at `path` on the disk (NULL: anywhere on it) is no more: a
 * later file there is another one. The tree is locked. */
static void disk_files_gone(const char *path)
{
    for (struct vfs_file *f = open_files; f != NULL; f = f->next) {
        if (f->node == NULL && (path == NULL || same_disk_path(f->path, path))) {
            f->gone = true;
        }
    }
}

/* The disk is the first block device a driver registered
 * (docs/io/BLOCK_LAYER.md); the file systems reach it through these. */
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
    case EXT2_READ_ONLY:
        return VFS_READ_ONLY;
    case EXT2_EXISTS:
        return VFS_EXISTS;
    case EXT2_NOT_EMPTY:
        return VFS_NOT_EMPTY;
    case EXT2_BAD_NAME:
        return VFS_BAD_NAME;
    case EXT2_FULL:
        return VFS_FULL;
    case EXT2_TOO_BIG:
        return VFS_TOO_BIG;
    }
    return VFS_IO_ERROR;
}

/* The ext2 volume, about to change: with the time for the inodes. */
static struct ext2_fs *changing_ext2(void)
{
    struct rtc_date date;
    /* Without a clock, some valid time: 0 would say that a deleted file was
     * never deleted. */
    disk_ext2.now = rtc_read(&date) == 0 ? rtc_unix_time(&date) : 1767225600; /* 2026 */
    return &disk_ext2;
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
        if (!disk_ext2.clean) {
            console_write("[fs] " VFS_DISK_PATH ": not cleanly unmounted (a change was cut short): "
                          "read-only until e2fsck has checked it\n");
        } else if (!disk_ext2.writable) {
            console_write("[fs] " VFS_DISK_PATH
                          ": read-only: it has features only reading is safe with\n");
        }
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
    disk_files_gone(NULL);
    disk_mounted = false;
    const enum fat_result r = fat_mount(&disk_fs, &device);
    disk_used_uid = 0;
    disk_is_ext2 = false;
    if (r == FAT_NOT_FAT) {
        const struct ext2_device ext2 = {device.context, disk_read, device.sectors, disk_write,
                                         disk_flush};
        disk_is_ext2 = ext2_mount(&disk_ext2, &ext2) == EXT2_OK;
    }
    disk_keeps_files = r == FAT_OK || (disk_is_ext2 && disk_ext2.writable);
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
    disk_files_gone(NULL);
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

bool vfs_disk_blank(void)
{
    enum { CHUNK = 128 };
    const struct block_device *disk = block_at(0);
    uint8_t *sectors = kmalloc(CHUNK * 512);
    bool blank = disk != NULL && sectors != NULL;
    for (uint64_t lba = 0; blank && lba < 2048 && lba < disk->sectors; lba += CHUNK) {
        const uint64_t left = disk->sectors - lba;
        const uint32_t count = left < CHUNK ? (uint32_t)left : CHUNK;
        blank = block_read(disk, lba, count, sectors);
        for (size_t i = 0; blank && i < count * 512u; i++) {
            blank = sectors[i] == 0;
        }
    }
    kfree(sectors);
    return blank;
}

enum vfs_error vfs_format_disk(const char *label)
{
    struct fat_device device;
    if (!disk_device(&device)) {
        return VFS_NO_DISK;
    }
    lock();
    disk_files_gone(NULL);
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

bool vfs_disk_keeps_files(void)
{
    return disk_mounted && disk_keeps_files;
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

/* ---- Permissions ----------------------------------------------------------- */

struct owner {
    uint32_t uid;
    uint16_t mode;
};

/* Whether the part of a path at `c` is `name`, in any case, as FAT's names
 * are found. */
static bool part_is(const char *c, size_t length, const char *name)
{
    size_t i = 0;
    for (; i < length && name[i] != '\0'; i++) {
        const char lower = c[i] >= 'A' && c[i] <= 'Z' ? (char)(c[i] + 32) : c[i];
        if (lower != name[i]) {
            return false;
        }
    }
    return i == length && name[i] == '\0';
}

static size_t part_length(const char *c)
{
    size_t n = 0;
    while (c[n] != '\0' && c[n] != '/') {
        n++;
    }
    return n;
}

/* The owner of a path on the FAT disk ("" or "/a/b"), from the path alone.
 * An unknown name under /home is root's alone. */
static struct owner fat_owner(const char *path)
{
    const struct owner everyone_reads = {0, 0755}, roots_alone = {0, 0700};
    if (*path == '\0') {
        return everyone_reads;
    }
    const char *first = path + 1;
    const size_t first_length = part_length(first);
    if (part_is(first, first_length, "etc")) {
        return roots_alone;
    }
    if (!part_is(first, first_length, "home") || first[first_length] == '\0') {
        return everyone_reads;
    }
    const char *second = first + first_length + 1;
    const size_t second_length = part_length(second);
    char name[ACCOUNT_NAME_MAX + 1];
    if (second_length > ACCOUNT_NAME_MAX) {
        return roots_alone;
    }
    for (size_t i = 0; i < second_length; i++) {
        name[i] = second[i] >= 'A' && second[i] <= 'Z' ? (char)(second[i] + 32) : second[i];
    }
    name[second_length] = '\0';
    uint32_t uid;
    return users_find(name, &uid) ? (struct owner){uid, 0700} : roots_alone;
}

/* The owner of what is at `path`; false if nothing is. The tree is locked. */
static bool owner_of(const char *path, struct owner *owner)
{
    if (in_proc(path) != NULL) {
        *owner = (struct owner){0, 0444};
        return true;
    }
    if (in_dev(path) != NULL) {
        *owner = (struct owner){0, 0666};
        return true;
    }
    const char *disk_path = on_disk(path);
    if (disk_path != NULL && disk_is_ext2) {
        struct ext2_stat st;
        if (ext2_stat(&disk_ext2, *disk_path ? disk_path : "/", &st) != EXT2_OK) {
            return false;
        }
        *owner = (struct owner){st.uid, st.mode};
        return true;
    }
    if (disk_path != NULL) {
        struct fat_stat st;
        *owner = fat_owner(disk_path);
        return fat_stat(&disk_fs, disk_path, &st) == FAT_OK;
    }
    const struct ramfs_node *node = ramfs_lookup(&memory_fs, memory_fs.root, path, NULL);
    if (node == NULL) {
        return false;
    }
    *owner = (struct owner){node->uid, node->mode};
    return true;
}

static bool allows(const struct owner *owner, uint32_t uid, unsigned int want)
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
    struct owner above = {0, 0}, owner;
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
    if (!memory_ready) {
        return VFS_NO_MEMORY;
    }
    lock();
    struct owner owner;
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
    if (!memory_ready) {
        return VFS_NO_MEMORY;
    }
    lock();
    const enum vfs_error denied = permit(path, 0);
    if (denied != VFS_OK) {
        return unlock(denied);
    }
    const char *disk_path = on_disk(path);
    if ((disk_path != NULL && !disk_is_ext2) || path_within(path, PROCFS_PATH) ||
        path_within(path, DEVFS_PATH)) {
        return unlock(VFS_NO_OWNERS);
    }
    struct owner owner;
    if (!owner_of(path, &owner)) {
        return unlock(VFS_NOT_FOUND);
    }
    const uint32_t caller = permission_uid();
    if (caller != 0 && (uid != NULL || caller != owner.uid)) {
        return unlock(VFS_DENIED);
    }
    owner.uid = uid != NULL ? *uid : owner.uid;
    owner.mode = mode != NULL ? *mode & 07777 : owner.mode;
    if (disk_path != NULL) {
        return unlock(from_ext2(
            ext2_set_owner(changing_ext2(), *disk_path ? disk_path : "/", owner.uid, owner.mode)));
    }
    struct ramfs_node *node = ramfs_lookup(&memory_fs, memory_fs.root, path, NULL);
    node->uid = owner.uid;
    node->mode = owner.mode;
    return unlock(VFS_OK);
}

enum vfs_error vfs_chmod(const char *path, uint16_t mode)
{
    return set_owner(path, NULL, &mode);
}

enum vfs_error vfs_chown(const char *path, uint32_t uid)
{
    return sched_current_uid() != 0 ? VFS_DENIED : set_owner(path, &uid, NULL);
}

/* vfs_stat() for what is in memory or on the disk; the tree is locked. */
static enum vfs_error stat_locked(const char *path, struct vfs_stat *stat)
{
    struct owner owner = {0, 0};
    (void)owner_of(path, &owner);
    *stat = (struct vfs_stat){.uid = owner.uid, .mode = owner.mode};
    const char *disk_path = on_disk(path);
    if (disk_path != NULL && disk_is_ext2) {
        struct ext2_stat st;
        const enum ext2_result r = ext2_stat(&disk_ext2, *disk_path ? disk_path : "/", &st);
        if (r == EXT2_OK) {
            stat->directory = st.directory;
            stat->size = st.size;
        }
        return from_ext2(r);
    }
    if (disk_path != NULL) {
        struct fat_stat st;
        const enum fat_result r = fat_stat(&disk_fs, disk_path, &st);
        if (r == FAT_OK) {
            stat->directory = st.directory;
            stat->size = st.size;
        }
        return from_fat(r);
    }
    enum ramfs_error e;
    const struct ramfs_node *node = ramfs_lookup(&memory_fs, memory_fs.root, path, &e);
    if (node != NULL) {
        stat->directory = node->type == RAMFS_DIRECTORY;
        stat->size = node->size;
    }
    return from_ramfs(e);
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
        *stat = (struct vfs_stat){false, size, 0, proc != NULL ? 0444 : 0666};
        return VFS_OK;
    }
    lock();
    const enum vfs_error denied = permit(path, 0);
    if (denied != VFS_OK) {
        return unlock(denied);
    }
    return unlock(stat_locked(path, stat));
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

/* The entries of a directory: `node`, or if NULL the one at `path`. The tree is
 * locked. */
static enum vfs_error list_locked(const char *path, const struct ramfs_node *node,
                                  vfs_list_fn callback, void *context)
{
    const char *disk_path = node != NULL ? NULL : on_disk(path);
    if (disk_path != NULL) {
        struct list_forward f = {callback, context};
        if (disk_is_ext2) {
            return from_ext2(ext2_list(&disk_ext2, *disk_path ? disk_path : "/", forward_ext2, &f));
        }
        return from_fat(fat_list(&disk_fs, disk_path, forward_fat, &f));
    }
    enum ramfs_error e = RAMFS_OK;
    if (node == NULL) {
        node = ramfs_lookup(&memory_fs, memory_fs.root, path, &e);
    }
    if (node == NULL) {
        return from_ramfs(e);
    }
    if (node->type != RAMFS_DIRECTORY) {
        return VFS_NOT_DIRECTORY;
    }
    for (const struct ramfs_node *c = node->first_child; c != NULL; c = c->next_sibling) {
        callback(context, c->name, c->type == RAMFS_DIRECTORY, c->size);
    }
    return VFS_OK;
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
    const enum vfs_error denied = permit(path, VFS_READ);
    if (denied != VFS_OK) {
        return unlock(denied);
    }
    return unlock(list_locked(path, NULL, callback, context));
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
    const enum vfs_error denied = permit(path, VFS_READ);
    if (denied != VFS_OK) {
        return unlock(denied);
    }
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

/* vfs_read() of `node`, or if NULL of the file at `path`; the tree is locked. */
static enum vfs_error read_locked(const char *path, const struct ramfs_node *node, uint64_t offset,
                                  uint8_t *out, size_t size, size_t *done)
{
    const char *disk_path = node != NULL ? NULL : on_disk(path);
    if (disk_path != NULL && disk_is_ext2) {
        uint32_t got;
        const uint32_t n = size < 0x40000000u ? (uint32_t)size : 0x40000000u;
        const enum ext2_result r = ext2_read(&disk_ext2, disk_path, offset, out, n, &got);
        *done = got;
        return from_ext2(r);
    }
    if (disk_path != NULL) {
        struct fat_stat st;
        enum fat_result r = fat_stat(&disk_fs, disk_path, &st);
        if (r != FAT_OK) {
            return from_fat(r);
        }
        if (st.directory) {
            return VFS_IS_DIRECTORY;
        }
        /* FAT sizes and offsets are 32-bit. */
        if (offset >= st.size || size == 0) {
            return VFS_OK;
        }
        const uint32_t n = size < st.size - offset ? (uint32_t)size : st.size - (uint32_t)offset;
        uint32_t got;
        r = fat_read(&disk_fs, disk_path, (uint32_t)offset, out, n, &got);
        *done = got;
        return from_fat(r);
    }
    enum ramfs_error e = RAMFS_OK;
    if (node == NULL) {
        node = ramfs_lookup(&memory_fs, memory_fs.root, path, &e);
    }
    if (node == NULL) {
        return from_ramfs(e);
    }
    if (node->type != RAMFS_FILE) {
        return VFS_IS_DIRECTORY;
    }
    if (offset < node->size) {
        const size_t n = node->size - offset < size ? (size_t)(node->size - offset) : size;
        memcpy(out, node->data + offset, n);
        *done = n;
    }
    return VFS_OK;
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
    const enum vfs_error denied = permit(path, VFS_READ);
    if (denied != VFS_OK) {
        return unlock(denied);
    }
    return unlock(read_locked(path, NULL, offset, out, size, done));
}

/* What the user's files and directories in memory take, in bytes. */
static size_t memory_used_by(uint32_t uid)
{
    size_t used = 0;
    /* Removed ones that a program still has open, too. */
    for (const struct ramfs_node *r = memory_fs.removed; r != NULL; r = r->next_sibling) {
        used += r->uid == uid ? USER_NODE_BYTES + r->capacity : 0;
    }
    const struct ramfs_node *n = memory_fs.root;
    for (;;) {
        if (n->uid == uid) {
            used += USER_NODE_BYTES + n->capacity;
        }
        if (n->first_child != NULL) {
            n = n->first_child;
            continue;
        }
        while (n != memory_fs.root && n->next_sibling == NULL) {
            n = n->parent;
        }
        if (n == memory_fs.root) {
            return used;
        }
        n = n->next_sibling;
    }
}

/* May the running user's files in memory grow by `bytes`? `file`: the one
 * that grows, counted as its owner's; NULL: a new one. */
static bool may_grow(const struct ramfs_node *file, size_t bytes)
{
    const uint32_t uid = sched_current_uid();
    const uint32_t owner = file != NULL ? file->uid : uid;
    if (uid == 0 || owner == 0) {
        return true;
    }
    const size_t used = memory_used_by(owner);
    return used <= USER_MEMORY_FILES_MAX && bytes <= USER_MEMORY_FILES_MAX - used;
}

/* What `uid` has on the disk, counted; false if it cannot be. */
static bool count_disk_used(uint32_t uid, uint64_t *used)
{
    if (disk_is_ext2) {
        return ext2_owned_blocks(&disk_ext2, uid, used) == EXT2_OK;
    }
    char home[ACCOUNT_NAME_MAX + 8] = "/home/";
    users_name(uid, home + 6);
    uint32_t *queue = kmalloc(FAT_TREE_QUEUE * sizeof *queue);
    uint32_t clusters = 0;
    const bool counted =
        queue != NULL && fat_tree_clusters(&disk_fs, home, queue, &clusters) == FAT_OK;
    kfree(queue);
    *used = clusters;
    return counted; /* no: a damaged home, or too many directories */
}

/* Whether `uid` may take `grows` more of the `all` there are; then they count. */
static bool disk_share_allows(uint32_t uid, uint64_t grows, uint64_t all)
{
    const uint64_t most = all / USER_DISK_SHARE;
    if (disk_used_uid != uid || disk_used + grows > most) {
        uint64_t used;
        if (!count_disk_used(uid, &used)) {
            return false;
        }
        disk_used_uid = uid;
        disk_used = used;
    }
    if (disk_used + grows > most) {
        return false;
    }
    disk_used += grows;
    return true;
}

/* As disk_may_grow(), on ext2, for a write of `size` bytes or a new directory.
 * shortcut: counts blocks that are there already as new, so the last few
 * writes below the limit may be refused; ask for the file's own blocks if
 * large files are written over in place there. */
static bool ext2_may_grow(uint64_t size)
{
    const uint32_t uid = sched_current_uid();
    if (uid == 0) {
        disk_used_uid = 0; /* root may give files away */
        return true;
    }
    /* With the blocks of pointers, the directory's, and the inode's share. */
    const uint64_t blocks = size / disk_ext2.block_size;
    const uint64_t grows =
        blocks + blocks / 128 + 12 + disk_ext2.blocks_count / disk_ext2.inodes_count;
    return disk_share_allows(uid, grows, disk_ext2.blocks_count);
}

/* May the running user write to `path` on the FAT disk, a file that then has
 * `size` bytes, or `added` to what it has? `spare`: clusters besides, for the
 * directory it is in. The tree is locked. */
static bool disk_may_grow(const char *path, uint64_t size, uint64_t added, uint32_t spare)
{
    const uint32_t uid = sched_current_uid();
    if (uid == 0) {
        disk_used_uid = 0; /* root may write in anyone's home */
        return true;
    }
    const uint64_t cluster = fat_cluster_bytes(&disk_fs);
    struct fat_stat st = {false, 0};
    const bool exists = fat_stat(&disk_fs, path, &st) == FAT_OK;
    const uint64_t end = size > st.size + added ? size : st.size + added;
    const uint64_t grows =
        (end + cluster - 1) / cluster - (st.size + cluster - 1) / cluster + (exists ? 0 : spare);
    if (grows == 0) {
        return true;
    }
    return disk_share_allows(uid, grows, disk_fs.cluster_count);
}

/* vfs_write() to what is in memory or on the disk; the tree is locked. */
static enum vfs_error write_locked(const char *path, const void *data, size_t size, bool append)
{
    const char *disk_path = on_disk(path);
    if (disk_path != NULL && size > 0xffffffffu) {
        return VFS_TOO_BIG;
    }
    if (disk_path != NULL && disk_is_ext2) {
        if (!ext2_may_grow(size)) {
            return VFS_FULL;
        }
        return from_ext2(ext2_write(changing_ext2(), disk_path, data, (uint32_t)size, append,
                                    sched_current_uid()));
    }
    if (disk_path != NULL) {
        if (!disk_may_grow(disk_path, append ? 0 : size, append ? size : 0, 1)) {
            return VFS_FULL;
        }
        return from_fat(fat_write(&disk_fs, disk_path, data, (uint32_t)size, append));
    }
    struct ramfs_node *file;
    const struct ramfs_node *old = ramfs_lookup(&memory_fs, memory_fs.root, path, NULL);
    const bool made = old == NULL;
    if (!may_grow(old, size + (made ? USER_NODE_BYTES : 0))) {
        return VFS_FULL;
    }
    enum ramfs_error e = ramfs_create(&memory_fs, memory_fs.root, path, &file);
    if (e == RAMFS_OK) {
        file->uid = made ? sched_current_uid() : file->uid;
        e = ramfs_write(&memory_fs, file, data, size, append);
    }
    return from_ramfs(e);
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
    const enum vfs_error denied = permit(path, VFS_WRITE);
    if (denied != VFS_OK) {
        return unlock(denied);
    }
    return unlock(write_locked(path, data, size, append));
}

/* vfs_write_at() to `node`, or if NULL to the file at `path`; the tree is locked. */
static enum vfs_error write_at_locked(const char *path, struct ramfs_node *node, uint32_t offset,
                                      const void *data, uint32_t size)
{
    if (node != NULL || on_disk(path) == NULL) {
        enum ramfs_error e = RAMFS_OK;
        if (node == NULL) {
            node = ramfs_lookup(&memory_fs, memory_fs.root, path, &e);
        }
        if (node == NULL) {
            return from_ramfs(e);
        }
        /* What it grows by: a write past its end fills the gap too. */
        const size_t end = (size_t)offset + size;
        if (!may_grow(node, end > node->size ? end - node->size : 0)) {
            return VFS_FULL;
        }
        return from_ramfs(ramfs_write_at(&memory_fs, node, offset, data, size));
    }
    if (disk_is_ext2) {
        if (!ext2_may_grow(size)) {
            return VFS_FULL;
        }
        return from_ext2(ext2_write_at(changing_ext2(), on_disk(path), offset, data, size));
    }
    if (!disk_may_grow(on_disk(path), (uint64_t)offset + size, 0, 0)) {
        return VFS_FULL;
    }
    return from_fat(fat_write_at(&disk_fs, on_disk(path), offset, data, size));
}

enum vfs_error vfs_write_at(const char *path, uint64_t offset, const void *data, size_t size)
{
    if (offset > VFS_WRITE_AT_MAX || size > VFS_WRITE_AT_MAX - offset) {
        return VFS_TOO_BIG;
    }
    if (memory_ready && !path_within(path, PROCFS_PATH) && !path_within(path, DEVFS_PATH)) {
        lock();
        const enum vfs_error denied = permit(path, VFS_WRITE);
        if (denied != VFS_OK) {
            return unlock(denied);
        }
        return unlock(write_at_locked(path, NULL, (uint32_t)offset, data, (uint32_t)size));
    }
    return vfs_write(path, data, size, false); /* /proc refuses; a device has no offset */
}

/* ---- Open files ------------------------------------------------------------ */

/* vfs_open(), all of it in one turn: what is checked is what is opened. */
static enum vfs_error open_locked(struct vfs_file *file, enum vfs_open_mode mode)
{
    const char *path = file->path;
    const bool writing = mode == VFS_OPEN_WRITE || mode == VFS_OPEN_APPEND;
    enum vfs_error error = permit(path, writing ? VFS_WRITE : VFS_READ);
    if (error != VFS_OK) {
        return error;
    }
    const char *proc = in_proc(path), *dev = in_dev(path);
    if (proc != NULL || dev != NULL) {
        if (proc != NULL ? !procfs_exists(proc) : !devfs_exists(dev)) {
            return VFS_NOT_FOUND;
        }
        file->made_on_read = true;
        return mode == VFS_OPEN_DIRECTORY ? VFS_NOT_DIRECTORY
               : proc != NULL && writing  ? VFS_READ_ONLY
                                          : VFS_OK;
    }
    struct vfs_stat st;
    error = stat_locked(path, &st);
    if (error == VFS_OK && st.directory != (mode == VFS_OPEN_DIRECTORY)) {
        return st.directory ? VFS_IS_DIRECTORY : VFS_NOT_DIRECTORY;
    }
    if (mode == VFS_OPEN_WRITE ? error == VFS_OK || error == VFS_NOT_FOUND
                               : mode == VFS_OPEN_APPEND && error == VFS_NOT_FOUND) {
        error = write_locked(path, "", 0, false);
    }
    if (error == VFS_OK && on_disk(path) == NULL) {
        file->node = ramfs_lookup(&memory_fs, memory_fs.root, path, NULL);
        ramfs_hold(file->node);
    }
    return error;
}

enum vfs_error vfs_open(struct vfs_file *file, const char *path, enum vfs_open_mode mode)
{
    if (!memory_ready) {
        return VFS_NO_MEMORY;
    }
    *file = (struct vfs_file){.path = ""};
    memcpy(file->path, path, strlen(path) + 1);
    lock();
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
        ramfs_release(&memory_fs, file->node);
    }
    unlock(VFS_OK);
}

enum vfs_error vfs_file_read(const struct vfs_file *file, uint64_t offset, void *buffer,
                             size_t size, size_t *done)
{
    if (file->made_on_read) {
        return vfs_read(file->path, offset, buffer, size, done);
    }
    *done = 0;
    lock();
    return unlock(file->gone ? VFS_NOT_FOUND
                             : read_locked(file->path, file->node, offset, buffer, size, done));
}

enum vfs_error vfs_file_append(const struct vfs_file *file, const void *data, size_t size)
{
    if (file->made_on_read) {
        return vfs_write(file->path, data, size, true);
    }
    lock();
    if (file->gone) {
        return unlock(VFS_NOT_FOUND);
    }
    if (file->node == NULL) {
        return unlock(write_locked(file->path, data, size, true));
    }
    if (!may_grow(file->node, size)) {
        return unlock(VFS_FULL);
    }
    return unlock(from_ramfs(ramfs_write(&memory_fs, file->node, data, size, true)));
}

enum vfs_error vfs_file_write_at(const struct vfs_file *file, uint64_t offset, const void *data,
                                 size_t size)
{
    if (file->made_on_read) {
        return vfs_write_at(file->path, offset, data, size);
    }
    if (offset > VFS_WRITE_AT_MAX || size > VFS_WRITE_AT_MAX - offset) {
        return VFS_TOO_BIG;
    }
    lock();
    return unlock(file->gone ? VFS_NOT_FOUND
                             : write_at_locked(file->path, file->node, (uint32_t)offset, data,
                                               (uint32_t)size));
}

enum vfs_error vfs_file_list(const struct vfs_file *file, vfs_list_fn callback, void *context)
{
    if (strcmp(file->path, PROCFS_PATH) == 0 || strcmp(file->path, DEVFS_PATH) == 0) {
        return vfs_list(file->path, callback, context);
    }
    lock();
    return unlock(file->gone ? VFS_NOT_FOUND
                             : list_locked(file->path, file->node, callback, context));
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
    const enum vfs_error denied = permit(path, ADD_ENTRY);
    if (denied != VFS_OK) {
        return unlock(denied);
    }
    const char *disk_path = on_disk(path);
    if (disk_path != NULL && disk_is_ext2) {
        if (!ext2_may_grow(disk_ext2.block_size)) {
            return unlock(VFS_FULL);
        }
        return unlock(from_ext2(ext2_mkdir(changing_ext2(), disk_path, sched_current_uid())));
    }
    if (disk_path != NULL) {
        if (!disk_may_grow(disk_path, 0, 0, 2)) {
            return unlock(VFS_FULL);
        }
        return unlock(from_fat(fat_mkdir(&disk_fs, disk_path)));
    }
    if (!may_grow(NULL, USER_NODE_BYTES)) {
        return unlock(VFS_FULL);
    }
    const enum ramfs_error e = ramfs_mkdir(&memory_fs, memory_fs.root, path);
    if (e == RAMFS_OK) {
        ramfs_lookup(&memory_fs, memory_fs.root, path, NULL)->uid = sched_current_uid();
    }
    return unlock(from_ramfs(e));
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
    const enum vfs_error denied = permit(path, REMOVE_ENTRY);
    if (denied != VFS_OK) {
        return unlock(denied);
    }
    if (disk_mounted && path_within(VFS_DISK_PATH, path)) {
        return unlock(VFS_BUSY);
    }
    const char *disk_path = on_disk(path);
    if (disk_path != NULL) {
        const enum vfs_error error = disk_is_ext2
                                         ? from_ext2(ext2_remove(changing_ext2(), disk_path))
                                         : from_fat(fat_remove(&disk_fs, disk_path));
        if (error == VFS_OK) {
            disk_files_gone(path);
        }
        return unlock(error);
    }
    return unlock(from_ramfs(ramfs_remove(&memory_fs, memory_fs.root, path, memory_fs.root)));
}
