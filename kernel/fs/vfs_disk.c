/*
 * kernel/fs/vfs_disk.c - The disk's FAT or ext2 as a file system. See mount.h.
 */
#include "drivers/rtc/rtc.h"
#include "kernel/fs/block.h"
#include "kernel/fs/mount.h"
#include "kernel/process/users.h"
#include "kernel/sched/sched.h"
#include "lib/fs/ext2.h"
#include "lib/fs/fat.h"
#include "mm/kheap.h"

/* shortcut: one volume of each type, for the one disk; allocate them when a
 * second disk can be mounted. */
static struct fat_fs disk_fs;
static struct ext2_fs disk_ext2;
static bool disk_is_ext2;
/* What one user may take of the disk, root excepted: a half, by the home on
 * FAT, by what the user owns on ext2. At most `disk_used` clusters or blocks
 * are in use by `disk_used_uid`: each write adds what it may take, a removal
 * takes nothing off, and all is counted afresh when the limit is reached. 0:
 * nobody's is known. */
#define USER_DISK_SHARE 2u
static uint32_t disk_used_uid;
static uint64_t disk_used;

/* ---- Errors -------------------------------------------------------------- */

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

/* ---- The device ------------------------------------------------------------- */

/* The disk is the first block device a driver registered
 * (docs/io/BLOCK_LAYER.md); the file systems reach it through these. */
static bool disk_read(void *context, uint64_t lba, uint32_t count, void *buffer)
{
    return block_read(context, lba, count, buffer);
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

/* ---- What a user may take --------------------------------------------------- */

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

struct list_forward {
    vfs_list_fn callback;
    void *context;
};

/* ---- FAT -------------------------------------------------------------------- */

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

/* The owner of a path on the FAT disk ("/" or "/a/b"), from the path alone.
 * An unknown name under /home is root's alone. */
static struct owner fat_owner(const char *path)
{
    const struct owner everyone_reads = {0, 0755}, roots_alone = {0, 0700};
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

static enum vfs_error fatfs_stat(void *fs, const char *path, struct vfs_stat *stat)
{
    struct fat_stat st;
    const enum fat_result r = fat_stat(fs, path, &st);
    if (r == FAT_OK) {
        const struct owner owner = fat_owner(path);
        *stat = (struct vfs_stat){st.directory, st.size, owner.uid, owner.mode};
    }
    return from_fat(r);
}

static void forward_fat(void *context, const char *name, bool directory, uint32_t size)
{
    const struct list_forward *f = context;
    f->callback(f->context, name, directory, size);
}

static enum vfs_error fatfs_list(void *fs, const char *path, void *node, vfs_list_fn callback,
                                 void *context)
{
    struct list_forward f = {callback, context};
    (void)node;
    return from_fat(fat_list(fs, path, forward_fat, &f));
}

static enum vfs_error fatfs_read(void *fs, const char *path, void *node, uint64_t offset,
                                 void *buffer, size_t size, size_t *done)
{
    struct fat_stat st;
    enum fat_result r = fat_stat(fs, path, &st);
    (void)node;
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
    uint32_t got = 0;
    r = fat_read(fs, path, (uint32_t)offset, buffer, n, &got);
    *done = got;
    return from_fat(r);
}

static enum vfs_error fatfs_write(void *fs, const char *path, void *node, const void *data,
                                  size_t size, bool append)
{
    (void)node;
    if (size > UINT32_MAX) {
        return VFS_TOO_BIG;
    }
    if (!disk_may_grow(path, append ? 0 : size, append ? size : 0, 1)) {
        return VFS_FULL;
    }
    return from_fat(fat_write(fs, path, data, (uint32_t)size, append));
}

static enum vfs_error fatfs_write_at(void *fs, const char *path, void *node, uint32_t offset,
                                     const void *data, uint32_t size)
{
    (void)node;
    if (!disk_may_grow(path, (uint64_t)offset + size, 0, 0)) {
        return VFS_FULL;
    }
    return from_fat(fat_write_at(fs, path, offset, data, size));
}

static enum vfs_error fatfs_mkdir(void *fs, const char *path)
{
    return disk_may_grow(path, 0, 0, 2) ? from_fat(fat_mkdir(fs, path)) : VFS_FULL;
}

static enum vfs_error fatfs_remove(void *fs, const char *path)
{
    return from_fat(fat_remove(fs, path));
}

static void fatfs_usage(void *context, char label[12], uint64_t *total, uint64_t *free)
{
    struct fat_fs *fs = context;
    uint32_t free_clusters = 0;
    fat_free_clusters(fs, &free_clusters);
    for (int i = 0; i < 12; i++) {
        label[i] = fs->label[i];
    }
    *total = (uint64_t)fs->cluster_count * fat_cluster_bytes(fs);
    *free = (uint64_t)free_clusters * fat_cluster_bytes(fs);
}

static enum vfs_error fatfs_check(void *fs, bool fix, struct fat_check *report,
                                  fat_problem_fn problem, void *context)
{
    void *memory = kmalloc(fat_check_memory(fs));
    if (memory == NULL) {
        return VFS_NO_MEMORY;
    }
    const enum fat_result r = fat_check(fs, memory, fix, report, problem, context);
    kfree(memory);
    return from_fat(r);
}

/* No set_owner(): the owners follow from the path. */
static const struct vfs_ops fat_ops = {
    .stat = fatfs_stat,
    .list = fatfs_list,
    .read = fatfs_read,
    .write = fatfs_write,
    .write_at = fatfs_write_at,
    .mkdir = fatfs_mkdir,
    .remove = fatfs_remove,
    .usage = fatfs_usage,
    .check = fatfs_check,
    .any_case = true,
};

/* ---- ext2 ------------------------------------------------------------------- */

/* The ext2 volume, about to change: with the time for the inodes. */
static struct ext2_fs *changing(void *context)
{
    struct ext2_fs *fs = context;
    struct rtc_date date;
    /* Without a clock, some valid time: 0 would say that a deleted file was
     * never deleted. */
    fs->now = rtc_read(&date) == 0 ? rtc_unix_time(&date) : 1767225600; /* 2026 */
    return fs;
}

static enum vfs_error ext2fs_stat(void *fs, const char *path, struct vfs_stat *stat)
{
    struct ext2_stat st;
    const enum ext2_result r = ext2_stat(fs, path, &st);
    if (r == EXT2_OK) {
        *stat = (struct vfs_stat){st.directory, st.size, st.uid, st.mode};
    }
    return from_ext2(r);
}

static enum vfs_error ext2fs_list(void *fs, const char *path, void *node, vfs_list_fn callback,
                                  void *context)
{
    (void)node;
    return from_ext2(ext2_list(fs, path, callback, context));
}

static enum vfs_error ext2fs_read(void *fs, const char *path, void *node, uint64_t offset,
                                  void *buffer, size_t size, size_t *done)
{
    uint32_t got = 0;
    const uint32_t n = size < 0x40000000u ? (uint32_t)size : 0x40000000u;
    const enum ext2_result r = ext2_read(fs, path, offset, buffer, n, &got);
    (void)node;
    *done = got;
    return from_ext2(r);
}

static enum vfs_error ext2fs_write(void *fs, const char *path, void *node, const void *data,
                                   size_t size, bool append)
{
    (void)node;
    if (size > UINT32_MAX) {
        return VFS_TOO_BIG;
    }
    if (!ext2_may_grow(size)) {
        return VFS_FULL;
    }
    return from_ext2(
        ext2_write(changing(fs), path, data, (uint32_t)size, append, sched_current_uid()));
}

static enum vfs_error ext2fs_write_at(void *fs, const char *path, void *node, uint32_t offset,
                                      const void *data, uint32_t size)
{
    (void)node;
    if (!ext2_may_grow(size)) {
        return VFS_FULL;
    }
    return from_ext2(ext2_write_at(changing(fs), path, offset, data, size));
}

static enum vfs_error ext2fs_mkdir(void *fs, const char *path)
{
    if (!ext2_may_grow(disk_ext2.block_size)) {
        return VFS_FULL;
    }
    return from_ext2(ext2_mkdir(changing(fs), path, sched_current_uid()));
}

static enum vfs_error ext2fs_remove(void *fs, const char *path)
{
    return from_ext2(ext2_remove(changing(fs), path));
}

static enum vfs_error ext2fs_set_owner(void *fs, const char *path, uint32_t uid, uint16_t mode)
{
    return from_ext2(ext2_set_owner(changing(fs), path, uid, mode));
}

static void ext2fs_usage(void *context, char label[12], uint64_t *total, uint64_t *free)
{
    const struct ext2_fs *fs = context;
    for (int i = 0; i < 11; i++) {
        label[i] = fs->label[i];
    }
    label[11] = '\0';
    *total = (uint64_t)fs->blocks_count * fs->block_size;
    *free = (uint64_t)fs->free_blocks * fs->block_size;
}

static const struct vfs_ops ext2_ops = {
    .stat = ext2fs_stat,
    .list = ext2fs_list,
    .read = ext2fs_read,
    .write = ext2fs_write,
    .write_at = ext2fs_write_at,
    .mkdir = ext2fs_mkdir,
    .remove = ext2fs_remove,
    .set_owner = ext2fs_set_owner,
    .usage = ext2fs_usage,
};

/* ---- Mounting --------------------------------------------------------------- */

enum vfs_error vfs_disk_open(struct vfs_mount *mount)
{
    struct fat_device device;
    if (!disk_device(&device)) {
        return VFS_NO_DISK;
    }
    disk_used_uid = 0;
    disk_is_ext2 = false;
    const enum fat_result r = fat_mount(&disk_fs, &device);
    if (r == FAT_OK) {
        *mount = (struct vfs_mount){
            .ops = &fat_ops,
            .fs = &disk_fs,
            .type = disk_fs.type == 12   ? "FAT12"
                    : disk_fs.type == 16 ? "FAT16"
                                         : "FAT32",
            .writable = true,
            .warning = disk_fs.mounted_dirty ? "not cleanly unmounted (a change was cut short); "
                                               "run checkfs -f"
                                             : NULL,
        };
        return VFS_OK;
    }
    const struct ext2_device ext2 = {device.context, disk_read, device.sectors, disk_write,
                                     disk_flush};
    /* A disk without FAT that holds ext2 is mounted from it. */
    if (r != FAT_NOT_FAT || ext2_mount(&disk_ext2, &ext2) != EXT2_OK) {
        return from_fat(r);
    }
    disk_is_ext2 = true;
    *mount = (struct vfs_mount){
        .ops = &ext2_ops,
        .fs = &disk_ext2,
        .type = "ext2",
        .writable = disk_ext2.writable,
        .warning = !disk_ext2.clean      ? "not cleanly unmounted (a change was cut short): "
                                           "read-only until e2fsck has checked it"
                   : !disk_ext2.writable ? "read-only: it has features only reading is safe with"
                                         : NULL,
    };
    return VFS_OK;
}

enum vfs_error vfs_disk_format(const char *label)
{
    struct fat_device device;
    return disk_device(&device) ? from_fat(fat_format(&device, label)) : VFS_NO_DISK;
}
