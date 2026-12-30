/*
 * kernel/fs/vfs_ram.c - The tree in memory as a file system. See mount.h.
 */
#include "kernel/fs/mount.h"
#include "kernel/process/programs.h"
#include "kernel/sched/sched.h"
#include "kernel/version.h"
#include "lib/fs/ramfs.h"
#include "lib/string.h"
#include "mm/kheap.h"

/* What one user's files in memory may take, root's excepted, and what each
 * file or directory counts as besides its bytes. */
#define USER_MEMORY_FILES_MAX (16u << 20)
#define USER_NODE_BYTES       1024u

static struct ramfs memory_fs;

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

/* ---- Operations -------------------------------------------------------------- */

static struct ramfs_node *lookup(const char *path, enum ramfs_error *error)
{
    return ramfs_lookup(&memory_fs, memory_fs.root, path, error);
}

/* `held`, or if NULL what is at `path`. */
static struct ramfs_node *node_of(const char *path, void *held, enum ramfs_error *error)
{
    *error = RAMFS_OK;
    return held != NULL ? held : lookup(path, error);
}

static enum vfs_error ram_stat(void *fs, const char *path, struct vfs_stat *stat)
{
    enum ramfs_error e;
    const struct ramfs_node *node = lookup(path, &e);
    (void)fs;
    if (node != NULL) {
        *stat = (struct vfs_stat){node->type == RAMFS_DIRECTORY, node->size, node->uid, node->mode};
    }
    return from_ramfs(e);
}

static enum vfs_error ram_list(void *fs, const char *path, void *held, vfs_list_fn callback,
                               void *context)
{
    enum ramfs_error e;
    const struct ramfs_node *node = node_of(path, held, &e);
    (void)fs;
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

static enum vfs_error ram_read(void *fs, const char *path, void *held, uint64_t offset,
                               void *buffer, size_t size, size_t *done)
{
    enum ramfs_error e;
    const struct ramfs_node *node = node_of(path, held, &e);
    (void)fs;
    if (node == NULL) {
        return from_ramfs(e);
    }
    if (node->type != RAMFS_FILE) {
        return VFS_IS_DIRECTORY;
    }
    if (offset < node->size) {
        const size_t n = node->size - offset < size ? (size_t)(node->size - offset) : size;
        memcpy(buffer, node->data + offset, n);
        *done = n;
    }
    return VFS_OK;
}

static enum vfs_error ram_write(void *fs, const char *path, void *held, const void *data,
                                size_t size, bool append)
{
    enum ramfs_error e;
    struct ramfs_node *file = node_of(path, held, &e);
    const bool made = file == NULL;
    (void)fs;
    if (!may_grow(file, size + (made ? USER_NODE_BYTES : 0))) {
        return VFS_FULL;
    }
    if (held == NULL) {
        e = ramfs_create(&memory_fs, memory_fs.root, path, &file);
    }
    if (e == RAMFS_OK) {
        file->uid = made ? sched_current_uid() : file->uid;
        e = ramfs_write(&memory_fs, file, data, size, append);
    }
    return from_ramfs(e);
}

static enum vfs_error ram_write_at(void *fs, const char *path, void *held, uint32_t offset,
                                   const void *data, uint32_t size)
{
    enum ramfs_error e;
    struct ramfs_node *node = node_of(path, held, &e);
    (void)fs;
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

static enum vfs_error ram_mkdir(void *fs, const char *path)
{
    (void)fs;
    if (!may_grow(NULL, USER_NODE_BYTES)) {
        return VFS_FULL;
    }
    const enum ramfs_error e = ramfs_mkdir(&memory_fs, memory_fs.root, path);
    if (e == RAMFS_OK) {
        lookup(path, NULL)->uid = sched_current_uid();
    }
    return from_ramfs(e);
}

static enum vfs_error ram_remove(void *fs, const char *path)
{
    (void)fs;
    return from_ramfs(ramfs_remove(&memory_fs, memory_fs.root, path, memory_fs.root));
}

static enum vfs_error ram_set_owner(void *fs, const char *path, uint32_t uid, uint16_t mode)
{
    enum ramfs_error e;
    struct ramfs_node *node = lookup(path, &e);
    (void)fs;
    if (node != NULL) {
        node->uid = uid;
        node->mode = mode;
    }
    return from_ramfs(e);
}

static void *ram_hold(void *fs, const char *path)
{
    struct ramfs_node *node = lookup(path, NULL);
    (void)fs;
    ramfs_hold(node);
    return node;
}

static void ram_release(void *fs, void *node)
{
    ramfs_release(fs, node);
}

static const struct vfs_ops ram_ops = {
    .stat = ram_stat,
    .list = ram_list,
    .read = ram_read,
    .write = ram_write,
    .write_at = ram_write_at,
    .mkdir = ram_mkdir,
    .remove = ram_remove,
    .set_owner = ram_set_owner,
    .hold = ram_hold,
    .release = ram_release,
};

/* ---- Setup ----------------------------------------------------------------- */

bool vfs_ram_init(struct vfs_mount *mount)
{
    static const char readme[] =
        "Welcome to " AUREON_NAME ".\n"
        "This filesystem lives in memory: what you write is gone after a reboot.\n"
        "Try: ls, cd, mkdir, edit, cat, rm. Type 'help' for every command.\n";
    if (ramfs_init(&memory_fs, kmalloc, kfree) != RAMFS_OK) {
        return false;
    }
    struct ramfs_node *file;
    ramfs_mkdir(&memory_fs, memory_fs.root, "home");
    ramfs_mkdir(&memory_fs, memory_fs.root, "tmp");
    ramfs_mkdir(&memory_fs, memory_fs.root, "disk");
    ramfs_mkdir(&memory_fs, memory_fs.root, "proc"); /* mounted on */
    ramfs_mkdir(&memory_fs, memory_fs.root, "dev");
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
    *mount = (struct vfs_mount){
        .path = "/", .ops = &ram_ops, .fs = &memory_fs, .type = "memory", .writable = true};
    return true;
}

size_t vfs_memory_bytes(void)
{
    return memory_fs.data_bytes;
}
