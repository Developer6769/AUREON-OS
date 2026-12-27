/*
 * lib/fs/ext2.c - An ext2 file system. See ext2.h.
 *
 * Reading: only fs->block holds a whole block (a directory's, or a file's
 * data); inodes, group descriptors and indirect block entries are read a
 * sector at a time into local buffers, so a lookup can run while a
 * directory block is in fs->block.
 *
 * Changing: every block but a file's data is changed in fs->cache and
 * written by sync(), which each step of a change ends with. Reads look in
 * the cache first. A pointer into the cache is good until the next
 * cache_get() or cache_new().
 */
#include "lib/fs/ext2.h"

#include <stddef.h>
#include <stdint.h>

#define SUPERBLOCK_OFFSET  1024
#define EXT2_MAGIC         0xef53
#define INCOMPAT_FILETYPE  0x0002u
#define REVISION_DYNAMIC   1
#define DIRECT_BLOCKS      12
#define NAME_MAX           255
#define DIRECTORY_MAX_SIZE (64u << 20) /* a larger one is taken as damage */

#define MODE_TYPE      0xf000u
#define MODE_DIRECTORY 0x4000u
#define MODE_REGULAR   0x8000u

#define MODE_LINK 0xa000u

/* Read-only compatible features: these two need nothing of a writer. */
#define RO_COMPAT_SPARSE_SUPER 0x0001u
#define RO_COMPAT_LARGE_FILE   0x0002u

#define STATE_CLEAN  0x0001u /* the superblock's state */
#define STATE_ERRORS 0x0002u

#define FLAG_IMMUTABLE   0x0010u /* an inode's flags */
#define FLAG_APPEND_ONLY 0x0020u
#define FLAG_INDEXED     0x1000u /* a directory's htree, which plain changes make stale */

#define LINKS_MAX       32000u
#define FILE_SIZE_LIMIT 0x7fffffffu
#define ATTRIBUTE_MAGIC 0xea020000u

/* The fields of an inode this driver uses (its first 128 bytes). */
struct inode {
    uint32_t number;
    uint16_t mode;
    uint16_t links;
    uint32_t uid;
    uint64_t size;
    uint32_t changed; /* when its contents were */
    uint32_t sectors; /* allocated, its indirect blocks included */
    uint32_t flags;
    uint32_t attributes; /* the block of extended attributes, or 0 */
    uint32_t block[15];
};

static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | p[1] << 8);
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void put16(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
}

static void put32(uint8_t *p, uint32_t value)
{
    put16(p, value);
    put16(p + 2, value >> 16);
}

static void copy_bytes(uint8_t *to, const uint8_t *from, uint32_t length)
{
    for (uint32_t i = 0; i < length; i++) {
        to[i] = from[i];
    }
}

static void zero_bytes(uint8_t *to, uint32_t length)
{
    for (uint32_t i = 0; i < length; i++) {
        to[i] = 0;
    }
}

/* `block` in the cache, or NULL. */
static struct ext2_cached *cached(const struct ext2_fs *fs, uint64_t block)
{
    for (int i = 0; block != 0 && i < EXT2_CACHE_SIZE; i++) {
        if (fs->cache[i].block == block) {
            return (struct ext2_cached *)&fs->cache[i];
        }
    }
    return NULL;
}

static bool read_sectors(const struct ext2_fs *fs, uint64_t lba, uint32_t count, void *buffer)
{
    if (lba > fs->device.sectors || count > fs->device.sectors - lba) {
        return false;
    }
    return fs->device.read(fs->device.context, lba, count, buffer);
}

/* `length` bytes at byte `offset` of the device, within one sector. */
static enum ext2_result read_small(const struct ext2_fs *fs, uint64_t offset, void *out,
                                   uint32_t length)
{
    uint8_t sector[EXT2_SECTOR_SIZE];
    const uint32_t within = (uint32_t)(offset % EXT2_SECTOR_SIZE);
    if (within + length > EXT2_SECTOR_SIZE) {
        return EXT2_CORRUPT;
    }
    uint8_t *bytes = out;
    const struct ext2_cached *c = cached(fs, offset / fs->block_size);
    if (c != NULL) {
        copy_bytes(bytes, c->data + offset % fs->block_size, length);
        return EXT2_OK;
    }
    if (!read_sectors(fs, offset / EXT2_SECTOR_SIZE, 1, sector)) {
        return EXT2_IO_ERROR;
    }
    for (uint32_t i = 0; i < length; i++) {
        bytes[i] = sector[within + i];
    }
    return EXT2_OK;
}

/* Disk block `block` into fs->block. */
static enum ext2_result read_block(struct ext2_fs *fs, uint32_t block)
{
    if (block == 0 || block >= fs->blocks_count) {
        return EXT2_CORRUPT;
    }
    const struct ext2_cached *c = cached(fs, block);
    if (c != NULL) {
        copy_bytes(fs->block, c->data, fs->block_size);
        return EXT2_OK;
    }
    const uint32_t per_block = fs->block_size / EXT2_SECTOR_SIZE;
    return read_sectors(fs, (uint64_t)block * per_block, per_block, fs->block) ? EXT2_OK
                                                                               : EXT2_IO_ERROR;
}

enum ext2_result ext2_mount(struct ext2_fs *fs, const struct ext2_device *device)
{
    fs->device = *device;
    fs->writable = false;
    fs->cache_clock = 0;
    for (int i = 0; i < EXT2_CACHE_SIZE; i++) {
        fs->cache[i].block = 0;
    }
    uint8_t sb[1024];
    if (!read_sectors(fs, SUPERBLOCK_OFFSET / EXT2_SECTOR_SIZE, 2, sb)) {
        return EXT2_IO_ERROR;
    }
    if (le16(sb + 56) != EXT2_MAGIC) {
        return EXT2_NOT_EXT2;
    }
    const uint32_t log_block = le32(sb + 24);
    const uint32_t revision = le32(sb + 76);
    const uint32_t incompatible = revision >= REVISION_DYNAMIC ? le32(sb + 96) : 0;
    if (log_block > 2 || (incompatible & ~INCOMPAT_FILETYPE) != 0) {
        return EXT2_UNSUPPORTED;
    }
    fs->block_size = 1024u << log_block;
    fs->inodes_count = le32(sb + 0);
    fs->blocks_count = le32(sb + 4);
    fs->free_blocks = le32(sb + 12);
    fs->free_inodes = le32(sb + 16);
    const uint32_t first_data_block = le32(sb + 20);
    const uint32_t blocks_per_group = le32(sb + 32);
    fs->first_data_block = first_data_block;
    fs->blocks_per_group = blocks_per_group;
    fs->inodes_per_group = le32(sb + 40);
    fs->inode_size = revision >= REVISION_DYNAMIC ? le16(sb + 88) : 128;
    if (fs->inode_size < 128 || fs->inode_size > fs->block_size ||
        (fs->inode_size & (fs->inode_size - 1)) != 0 || blocks_per_group == 0 ||
        fs->inodes_per_group == 0 || fs->inodes_per_group > fs->block_size * 8 ||
        fs->blocks_count == 0 || first_data_block >= fs->blocks_count ||
        (uint64_t)fs->blocks_count * (fs->block_size / EXT2_SECTOR_SIZE) > device->sectors) {
        return EXT2_CORRUPT;
    }
    fs->group_count =
        (fs->blocks_count - first_data_block + blocks_per_group - 1) / blocks_per_group;
    fs->first_descriptor_block = first_data_block + 1;
    const uint64_t descriptor_blocks =
        ((uint64_t)fs->group_count * 32 + fs->block_size - 1) / fs->block_size;
    if (fs->inodes_count == 0 ||
        (uint64_t)fs->inodes_per_group * fs->group_count < fs->inodes_count ||
        fs->first_descriptor_block + descriptor_blocks > fs->blocks_count) {
        return EXT2_CORRUPT;
    }
    for (int i = 0; i < 16; i++) {
        const char c = (char)sb[120 + i];
        fs->label[i] = c >= ' ' && c < 0x7f ? c : '\0';
    }
    fs->label[16] = '\0';

    fs->first_inode = revision >= REVISION_DYNAMIC ? le32(sb + 84) : 11;
    fs->typed_entries = (incompatible & INCOMPAT_FILETYPE) != 0;
    fs->next_block = first_data_block;
    fs->clean = (le16(sb + 58) & (STATE_CLEAN | STATE_ERRORS)) == STATE_CLEAN;
    const uint32_t read_only = revision >= REVISION_DYNAMIC ? le32(sb + 100) : 0;
    copy_bytes(fs->superblock, sb, sizeof fs->superblock);
    fs->writable = device->write != NULL && fs->clean &&
                   (read_only & ~(RO_COMPAT_SPARSE_SUPER | RO_COMPAT_LARGE_FILE)) == 0 &&
                   blocks_per_group <= fs->block_size * 8 && fs->first_inode > EXT2_ROOT_INODE &&
                   fs->free_blocks < fs->blocks_count && fs->free_inodes < fs->inodes_count;
    return EXT2_OK;
}

/* Where inode `number` is: a block of its group's inode table, and the
 * offset in it. */
static enum ext2_result find_inode(const struct ext2_fs *fs, uint32_t number, uint32_t *block,
                                   uint32_t *offset)
{
    if (number == 0 || number > fs->inodes_count) {
        return EXT2_CORRUPT;
    }
    const uint32_t group = (number - 1) / fs->inodes_per_group;
    const uint32_t index = (number - 1) % fs->inodes_per_group;
    if (group >= fs->group_count) {
        return EXT2_CORRUPT;
    }
    uint8_t descriptor[32];
    const enum ext2_result r =
        read_small(fs, (uint64_t)fs->first_descriptor_block * fs->block_size + (uint64_t)group * 32,
                   descriptor, sizeof descriptor);
    if (r != EXT2_OK) {
        return r;
    }
    const uint32_t table = le32(descriptor + 8);
    const uint64_t table_blocks =
        ((uint64_t)fs->inodes_per_group * fs->inode_size + fs->block_size - 1) / fs->block_size;
    if (table == 0 || table + table_blocks > fs->blocks_count) {
        return EXT2_CORRUPT;
    }
    const uint32_t per_block = fs->block_size / fs->inode_size;
    *block = table + index / per_block;
    *offset = index % per_block * fs->inode_size;
    return EXT2_OK;
}

static enum ext2_result read_inode(struct ext2_fs *fs, uint32_t number, struct inode *inode)
{
    uint32_t block, offset;
    enum ext2_result r = find_inode(fs, number, &block, &offset);
    if (r != EXT2_OK) {
        return r;
    }
    uint8_t raw[128];
    r = read_small(fs, (uint64_t)block * fs->block_size + offset, raw, sizeof raw);
    if (r != EXT2_OK) {
        return r;
    }
    inode->number = number;
    inode->changed = le32(raw + 16);
    inode->links = le16(raw + 26);
    inode->sectors = le32(raw + 28);
    inode->flags = le32(raw + 32);
    inode->attributes = le32(raw + 104);
    inode->mode = le16(raw + 0);
    inode->uid = le16(raw + 2) | (uint32_t)le16(raw + 120) << 16;
    inode->size = le32(raw + 4);
    if ((inode->mode & MODE_TYPE) == MODE_REGULAR) {
        inode->size |= (uint64_t)le32(raw + 108) << 32; /* large_file */
    }
    for (int i = 0; i < 15; i++) {
        inode->block[i] = le32(raw + 40 + 4 * i);
    }
    return EXT2_OK;
}

/* Entry `index` of indirect block `block` (0: a hole, so 0). */
static enum ext2_result indirect(struct ext2_fs *fs, uint32_t block, uint64_t index, uint32_t *out)
{
    if (block == 0) {
        *out = 0;
        return EXT2_OK;
    }
    if (block >= fs->blocks_count || index >= fs->block_size / 4) {
        return EXT2_CORRUPT;
    }
    uint8_t entry[4];
    const enum ext2_result r =
        read_small(fs, (uint64_t)block * fs->block_size + index * 4, entry, sizeof entry);
    *out = le32(entry);
    return r;
}

/* The disk block holding the file's block `n`; 0 for a hole. */
static enum ext2_result map(struct ext2_fs *fs, const struct inode *inode, uint64_t n,
                            uint32_t *block)
{
    const uint64_t per = fs->block_size / 4;
    enum ext2_result r = EXT2_OK;
    if (n < DIRECT_BLOCKS) {
        *block = inode->block[n];
    } else if ((n -= DIRECT_BLOCKS) < per) {
        r = indirect(fs, inode->block[12], n, block);
    } else if ((n -= per) < per * per) {
        uint32_t middle;
        r = indirect(fs, inode->block[13], n / per, &middle);
        if (r == EXT2_OK) {
            r = indirect(fs, middle, n % per, block);
        }
    } else if ((n -= per * per) < per * per * per) {
        uint32_t first, second;
        r = indirect(fs, inode->block[14], n / (per * per), &first);
        if (r == EXT2_OK) {
            r = indirect(fs, first, (n / per) % per, &second);
        }
        if (r == EXT2_OK) {
            r = indirect(fs, second, n % per, block);
        }
    } else {
        return EXT2_CORRUPT;
    }
    if (r == EXT2_OK && *block >= fs->blocks_count) {
        return EXT2_CORRUPT;
    }
    return r;
}

/* Called for each entry of a directory; returns true to stop. */
typedef bool (*entry_fn)(struct ext2_fs *fs, void *context, const char *name, uint32_t inode,
                         uint8_t type);

static enum ext2_result each_entry(struct ext2_fs *fs, const struct inode *directory,
                                   entry_fn visit, void *context)
{
    if ((directory->mode & MODE_TYPE) != MODE_DIRECTORY) {
        return EXT2_NOT_DIRECTORY;
    }
    if (directory->size > DIRECTORY_MAX_SIZE) {
        return EXT2_CORRUPT;
    }
    const uint64_t blocks = (directory->size + fs->block_size - 1) / fs->block_size;
    for (uint64_t n = 0; n < blocks; n++) {
        uint32_t block;
        enum ext2_result r = map(fs, directory, n, &block);
        if (r != EXT2_OK) {
            return r;
        }
        if (block == 0) {
            continue; /* a hole holds no entries */
        }
        if ((r = read_block(fs, block)) != EXT2_OK) {
            return r;
        }
        for (uint32_t at = 0; at + 8 <= fs->block_size;) {
            const uint8_t *e = fs->block + at;
            const uint32_t number = le32(e);
            const uint32_t record = le16(e + 4);
            const uint32_t length = e[6];
            if (record < 8 || record % 4 != 0 || at + record > fs->block_size ||
                length > record - 8) {
                return EXT2_CORRUPT;
            }
            char name[NAME_MAX + 1];
            for (uint32_t i = 0; i < length; i++) {
                name[i] = (char)e[8 + i];
            }
            name[length] = '\0';
            const bool dots = (length == 1 && name[0] == '.') ||
                              (length == 2 && name[0] == '.' && name[1] == '.');
            if (number != 0 && length > 0 && !dots && visit(fs, context, name, number, e[7])) {
                return EXT2_OK;
            }
            at += record;
        }
    }
    return EXT2_OK;
}

struct find {
    const char *name;
    uint32_t length;
    uint32_t found;
};

static bool find_entry(struct ext2_fs *fs, void *context, const char *name, uint32_t inode,
                       uint8_t type)
{
    (void)fs;
    (void)type;
    struct find *f = context;
    uint32_t i = 0;
    while (i < f->length && name[i] == f->name[i]) {
        i++;
    }
    if (i == f->length && name[i] == '\0') {
        f->found = inode;
        return true;
    }
    return false;
}

/* The inode at `path`. */
static enum ext2_result resolve(struct ext2_fs *fs, const char *path, struct inode *inode)
{
    enum ext2_result r = read_inode(fs, EXT2_ROOT_INODE, inode);
    while (r == EXT2_OK) {
        while (*path == '/') {
            path++;
        }
        if (*path == '\0') {
            return EXT2_OK;
        }
        struct find f = {path, 0, 0};
        while (path[f.length] != '\0' && path[f.length] != '/') {
            if (++f.length > NAME_MAX) {
                return EXT2_NOT_FOUND;
            }
        }
        r = each_entry(fs, inode, find_entry, &f);
        if (r != EXT2_OK) {
            return r;
        }
        if (f.found == 0) {
            return EXT2_NOT_FOUND;
        }
        path += f.length;
        r = read_inode(fs, f.found, inode);
    }
    return r;
}

enum ext2_result ext2_stat(struct ext2_fs *fs, const char *path, struct ext2_stat *stat)
{
    struct inode inode;
    const enum ext2_result r = resolve(fs, path, &inode);
    if (r == EXT2_OK) {
        stat->directory = (inode.mode & MODE_TYPE) == MODE_DIRECTORY;
        stat->size = stat->directory ? 0 : inode.size;
        stat->uid = inode.uid;
        stat->mode = inode.mode & 07777;
    }
    return r;
}

enum ext2_result ext2_owned_blocks(struct ext2_fs *fs, uint32_t uid, uint64_t *blocks)
{
    const uint32_t per_block = fs->block_size / fs->inode_size;
    uint64_t inodes = 0, sectors = 0;
    for (uint64_t first = 1; first <= fs->inodes_count;) {
        uint32_t block, offset;
        enum ext2_result r = find_inode(fs, (uint32_t)first, &block, &offset);
        if (r != EXT2_OK || (r = read_block(fs, block)) != EXT2_OK) {
            return r;
        }
        /* The rest of this block, or of the group, whose table ends in it. */
        const uint64_t in_group = fs->inodes_per_group - (first - 1) % fs->inodes_per_group;
        for (uint32_t i = offset / fs->inode_size, left = (uint32_t)in_group;
             i < per_block && left > 0 && first <= fs->inodes_count; i++, left--, first++) {
            const uint8_t *raw = fs->block + i * fs->inode_size;
            if (le16(raw + 26) != 0 && (le16(raw + 2) | (uint32_t)le16(raw + 120) << 16) == uid) {
                inodes++;
                sectors += le32(raw + 28);
            }
        }
    }
    *blocks = sectors / (fs->block_size / EXT2_SECTOR_SIZE) +
              inodes * (fs->blocks_count / fs->inodes_count + 1);
    return EXT2_OK;
}

struct listing {
    ext2_list_fn callback;
    void *context;
    enum ext2_result error;
};

static bool list_entry(struct ext2_fs *fs, void *context, const char *name, uint32_t number,
                       uint8_t type)
{
    (void)type;
    struct listing *l = context;
    struct inode inode;
    l->error = read_inode(fs, number, &inode);
    if (l->error != EXT2_OK) {
        return true;
    }
    const bool directory = (inode.mode & MODE_TYPE) == MODE_DIRECTORY;
    l->callback(l->context, name, directory, directory ? 0 : inode.size);
    return false;
}

enum ext2_result ext2_list(struct ext2_fs *fs, const char *path, ext2_list_fn callback,
                           void *context)
{
    struct inode inode;
    enum ext2_result r = resolve(fs, path, &inode);
    if (r != EXT2_OK) {
        return r;
    }
    struct listing l = {callback, context, EXT2_OK};
    r = each_entry(fs, &inode, list_entry, &l);
    return r != EXT2_OK ? r : l.error;
}

enum ext2_result ext2_read(struct ext2_fs *fs, const char *path, uint64_t offset, void *buffer,
                           uint32_t size, uint32_t *done)
{
    *done = 0;
    struct inode inode;
    enum ext2_result r = resolve(fs, path, &inode);
    if (r != EXT2_OK) {
        return r;
    }
    if ((inode.mode & MODE_TYPE) == MODE_DIRECTORY) {
        return EXT2_IS_DIRECTORY;
    }
    if ((inode.mode & MODE_TYPE) != MODE_REGULAR) {
        return EXT2_UNSUPPORTED; /* a link or a device */
    }
    if (offset >= inode.size) {
        return EXT2_OK;
    }
    if (size > inode.size - offset) {
        size = (uint32_t)(inode.size - offset);
    }
    uint8_t *out = buffer;
    while (*done < size) {
        const uint64_t at = offset + *done;
        const uint32_t within = (uint32_t)(at % fs->block_size);
        uint32_t chunk = fs->block_size - within;
        if (chunk > size - *done) {
            chunk = size - *done;
        }
        uint32_t block;
        if ((r = map(fs, &inode, at / fs->block_size, &block)) != EXT2_OK) {
            return r;
        }
        if (block == 0) {
            for (uint32_t i = 0; i < chunk; i++) {
                out[*done + i] = 0; /* a hole reads as zeros */
            }
        } else {
            if ((r = read_block(fs, block)) != EXT2_OK) {
                return r;
            }
            for (uint32_t i = 0; i < chunk; i++) {
                out[*done + i] = fs->block[within + i];
            }
        }
        *done += chunk;
    }
    return EXT2_OK;
}

/* ---- Changes: the cache ---------------------------------------------------- */

static enum ext2_result write_back(struct ext2_fs *fs, struct ext2_cached *c)
{
    const uint32_t per_block = fs->block_size / EXT2_SECTOR_SIZE;
    if (c->block != 0 && c->dirty &&
        !fs->device.write(fs->device.context, (uint64_t)c->block * per_block, per_block, c->data)) {
        return EXT2_IO_ERROR;
    }
    c->dirty = false;
    return EXT2_OK;
}

/* A cache entry for `block`, its data as it was in there or (*fresh) to be
 * filled in; the one unused for longest makes room. */
static enum ext2_result cache_entry(struct ext2_fs *fs, uint32_t block, struct ext2_cached **entry,
                                    bool *fresh)
{
    if (block < fs->first_descriptor_block || block >= fs->blocks_count) {
        return EXT2_CORRUPT;
    }
    struct ext2_cached *c = cached(fs, block);
    *fresh = c == NULL;
    if (c == NULL) {
        c = &fs->cache[0];
        for (int i = 1; i < EXT2_CACHE_SIZE; i++) {
            if (fs->cache[i].block == 0 || (c->block != 0 && fs->cache[i].used < c->used)) {
                c = &fs->cache[i];
            }
        }
        const enum ext2_result r = write_back(fs, c);
        if (r != EXT2_OK) {
            return r;
        }
        c->block = 0; /* until it is filled in */
    }
    c->used = ++fs->cache_clock;
    *entry = c;
    return EXT2_OK;
}

/* `block`, to change: *data is written by sync(). */
static enum ext2_result cache_get(struct ext2_fs *fs, uint32_t block, uint8_t **data)
{
    struct ext2_cached *c;
    bool fresh;
    const enum ext2_result r = cache_entry(fs, block, &c, &fresh);
    if (r != EXT2_OK) {
        return r;
    }
    const uint32_t per_block = fs->block_size / EXT2_SECTOR_SIZE;
    if (fresh && !read_sectors(fs, (uint64_t)block * per_block, per_block, c->data)) {
        return EXT2_IO_ERROR;
    }
    c->block = block;
    c->dirty = true;
    *data = c->data;
    return EXT2_OK;
}

/* The same for a block just allocated: all zeros, whatever the disk has. */
static enum ext2_result cache_new(struct ext2_fs *fs, uint32_t block, uint8_t **data)
{
    struct ext2_cached *c;
    bool fresh;
    const enum ext2_result r = cache_entry(fs, block, &c, &fresh);
    if (r != EXT2_OK) {
        return r;
    }
    zero_bytes(c->data, fs->block_size);
    c->block = block;
    c->dirty = true;
    *data = c->data;
    return EXT2_OK;
}

/* `block` is free, or holds a file's data now: nothing to write. */
static void cache_forget(struct ext2_fs *fs, uint32_t block)
{
    struct ext2_cached *c = cached(fs, block);
    if (c != NULL) {
        c->block = 0;
    }
}

static bool flush_device(const struct ext2_fs *fs)
{
    return fs->device.flush == NULL || fs->device.flush(fs->device.context);
}

/* Everything changed so far onto the disk, before anything that follows. */
static enum ext2_result sync(struct ext2_fs *fs)
{
    for (int i = 0; i < EXT2_CACHE_SIZE; i++) {
        const enum ext2_result r = write_back(fs, &fs->cache[i]);
        if (r != EXT2_OK) {
            return r;
        }
    }
    return flush_device(fs) ? EXT2_OK : EXT2_IO_ERROR;
}

/* ---- Changes: their frame --------------------------------------------------- */

static enum ext2_result write_superblock(struct ext2_fs *fs, bool clean)
{
    uint8_t *sb = fs->superblock;
    put32(sb + 12, fs->free_blocks);
    put32(sb + 16, fs->free_inodes);
    put32(sb + 48, fs->now);
    put16(sb + 58, clean ? STATE_CLEAN : 0);
    return fs->device.write(fs->device.context, SUPERBLOCK_OFFSET / EXT2_SECTOR_SIZE, 1, sb) &&
                   flush_device(fs)
               ? EXT2_OK
               : EXT2_IO_ERROR;
}

/* Everything that can be refused is refused before begin(). From here to
 * end() the disk says that it is not clean. */
static enum ext2_result begin(struct ext2_fs *fs)
{
    const enum ext2_result r = write_superblock(fs, false);
    if (r != EXT2_OK) {
        fs->writable = false;
    }
    return r;
}

/* The end of a change, with its result so far. After an error the volume
 * stays marked, and is only read from now on: from the disk, where what the
 * change had not finished is not pointed to. */
static enum ext2_result end(struct ext2_fs *fs, enum ext2_result r)
{
    if (r == EXT2_OK) {
        r = sync(fs);
    }
    if (r == EXT2_OK) {
        r = write_superblock(fs, true);
    }
    if (r != EXT2_OK) {
        fs->writable = false;
        for (int i = 0; i < EXT2_CACHE_SIZE; i++) {
            fs->cache[i].block = 0;
        }
    }
    return r;
}

/* ---- Changes: blocks and inodes in use --------------------------------------- */

/* Group `group`'s descriptor, in the cache. */
static enum ext2_result get_descriptor(struct ext2_fs *fs, uint32_t group, uint8_t **descriptor)
{
    const uint32_t per_block = fs->block_size / 32;
    uint8_t *data;
    const enum ext2_result r = cache_get(fs, fs->first_descriptor_block + group / per_block, &data);
    *descriptor = r == EXT2_OK ? data + group % per_block * 32 : NULL;
    return r;
}

/* Add `change` to a 16-bit count in a descriptor. */
static enum ext2_result count(struct ext2_fs *fs, uint32_t group, uint32_t offset, int change)
{
    uint8_t *descriptor;
    const enum ext2_result r = get_descriptor(fs, group, &descriptor);
    if (r != EXT2_OK) {
        return r;
    }
    const int value = (int)le16(descriptor + offset) + change;
    if (value < 0 || value > 0xffff) {
        return EXT2_CORRUPT;
    }
    put16(descriptor + offset, (uint32_t)value);
    return EXT2_OK;
}

#define GROUP_BLOCK_BITMAP 0
#define GROUP_INODE_BITMAP 4
#define GROUP_INODE_TABLE  8
#define GROUP_FREE_BLOCKS  12
#define GROUP_FREE_INODES  14
#define GROUP_DIRECTORIES  16

/* Whether `block` may hold a file's or a directory's data: on a damaged
 * volume a file could claim the bitmaps, and writing to it would do the
 * rest of the damage. */
static enum ext2_result check_data_block(struct ext2_fs *fs, uint32_t block)
{
    const uint32_t descriptor_blocks =
        (uint32_t)(((uint64_t)fs->group_count * 32 + fs->block_size - 1) / fs->block_size);
    if (block < fs->first_descriptor_block + descriptor_blocks || block >= fs->blocks_count) {
        return EXT2_CORRUPT;
    }
    uint8_t *d;
    const enum ext2_result r =
        get_descriptor(fs, (block - fs->first_data_block) / fs->blocks_per_group, &d);
    if (r != EXT2_OK) {
        return r;
    }
    const uint32_t table = le32(d + GROUP_INODE_TABLE);
    const uint32_t table_blocks =
        (fs->inodes_per_group * fs->inode_size + fs->block_size - 1) / fs->block_size;
    return block == le32(d + GROUP_BLOCK_BITMAP) || block == le32(d + GROUP_INODE_BITMAP) ||
                   (block >= table && block - table < table_blocks)
               ? EXT2_CORRUPT
               : EXT2_OK;
}

/* Take the first clear bit of a bitmap from bit `from` up to `limit`; *bit
 * is `limit` if there is none. */
static enum ext2_result take_bit(struct ext2_fs *fs, uint32_t bitmap, uint32_t from, uint32_t limit,
                                 uint32_t *bit)
{
    uint8_t *data;
    const enum ext2_result r = cache_get(fs, bitmap, &data);
    if (r != EXT2_OK) {
        return r;
    }
    uint32_t i = from;
    while (i < limit && (data[i / 8] & 1u << i % 8) != 0) {
        i += i % 8 == 0 && data[i / 8] == 0xff ? 8 : 1;
    }
    *bit = i < limit ? i : limit;
    if (i < limit) {
        data[i / 8] |= (uint8_t)(1u << i % 8);
    }
    return EXT2_OK;
}

static enum ext2_result clear_bit(struct ext2_fs *fs, uint32_t bitmap, uint32_t bit)
{
    uint8_t *data;
    const enum ext2_result r = cache_get(fs, bitmap, &data);
    if (r != EXT2_OK) {
        return r;
    }
    if ((data[bit / 8] & 1u << bit % 8) == 0) {
        return EXT2_CORRUPT; /* free already: two files share it */
    }
    data[bit / 8] &= (uint8_t) ~(1u << bit % 8);
    return EXT2_OK;
}

/* A free block for `inode`, after the last one given out if possible. */
static enum ext2_result allocate_block(struct ext2_fs *fs, struct inode *inode, uint32_t *block)
{
    const uint32_t start = fs->next_block - fs->first_data_block;
    /* The first group once more at the end, for the part before `start`. */
    for (uint32_t i = 0; i <= fs->group_count; i++) {
        const uint32_t group = (start / fs->blocks_per_group + i) % fs->group_count;
        const uint32_t first = fs->first_data_block + group * fs->blocks_per_group;
        const uint32_t rest = fs->blocks_count - first;
        const uint32_t limit = rest < fs->blocks_per_group ? rest : fs->blocks_per_group;
        uint8_t *d;
        enum ext2_result r = get_descriptor(fs, group, &d);
        if (r != EXT2_OK) {
            return r;
        }
        if (le16(d + GROUP_FREE_BLOCKS) == 0) {
            continue;
        }
        uint32_t bit;
        r = take_bit(fs, le32(d + GROUP_BLOCK_BITMAP), i == 0 ? start % fs->blocks_per_group : 0,
                     limit, &bit);
        if (r != EXT2_OK) {
            return r;
        }
        if (bit == limit) {
            continue;
        }
        *block = first + bit;
        r = check_data_block(fs, *block);
        if (r == EXT2_OK) {
            r = count(fs, group, GROUP_FREE_BLOCKS, -1);
        }
        if (r != EXT2_OK || fs->free_blocks == 0) {
            return r != EXT2_OK ? r : EXT2_CORRUPT;
        }
        fs->free_blocks--;
        fs->next_block = *block + 1 < fs->blocks_count ? *block + 1 : fs->first_data_block;
        inode->sectors += fs->block_size / EXT2_SECTOR_SIZE;
        return EXT2_OK;
    }
    return EXT2_CORRUPT; /* the counts said that there was room */
}

static enum ext2_result free_block(struct ext2_fs *fs, uint32_t block)
{
    enum ext2_result r = check_data_block(fs, block);
    if (r != EXT2_OK) {
        return r;
    }
    const uint32_t group = (block - fs->first_data_block) / fs->blocks_per_group;
    uint8_t *d;
    r = get_descriptor(fs, group, &d);
    if (r == EXT2_OK) {
        r = clear_bit(fs, le32(d + GROUP_BLOCK_BITMAP),
                      (block - fs->first_data_block) % fs->blocks_per_group);
    }
    if (r == EXT2_OK) {
        r = count(fs, group, GROUP_FREE_BLOCKS, 1);
    }
    if (r == EXT2_OK) {
        fs->free_blocks++;
        cache_forget(fs, block);
    }
    return r;
}

/* Free the tree of pointers under `block`, `depth` levels of them above the
 * data. The depth ends it, and a block met twice is free already. */
static enum ext2_result free_tree(struct ext2_fs *fs, uint32_t block, int depth)
{
    if (block == 0) {
        return EXT2_OK; /* a hole */
    }
    if (depth > 0) { /* its pointers are read from the cache then */
        uint8_t *pointers;
        const enum ext2_result r = cache_get(fs, block, &pointers);
        if (r != EXT2_OK) {
            return r;
        }
    }
    for (uint32_t i = 0; depth > 0 && i < fs->block_size / 4; i++) {
        uint32_t next;
        enum ext2_result r = indirect(fs, block, i, &next);
        if (r == EXT2_OK) {
            r = free_tree(fs, next, depth - 1);
        }
        if (r != EXT2_OK) {
            return r;
        }
    }
    return free_block(fs, block);
}

static enum ext2_result free_contents(struct ext2_fs *fs, const struct inode *inode)
{
    enum ext2_result r = EXT2_OK;
    for (int i = 0; i < 15 && r == EXT2_OK; i++) {
        r = free_tree(fs, inode->block[i], i < DIRECT_BLOCKS ? 0 : i - DIRECT_BLOCKS + 1);
    }
    return r;
}

/* Write the fields of `inode` back; `made`: it is new, so all else is 0. */
static enum ext2_result write_inode(struct ext2_fs *fs, const struct inode *inode, bool made)
{
    uint32_t block, offset;
    uint8_t *data;
    enum ext2_result r = find_inode(fs, inode->number, &block, &offset);
    if (r == EXT2_OK) {
        r = cache_get(fs, block, &data);
    }
    if (r != EXT2_OK) {
        return r;
    }
    uint8_t *raw = data + offset;
    if (made) {
        zero_bytes(raw, fs->inode_size);
        put32(raw + 8, fs->now); /* read last */
    }
    put16(raw + 0, inode->mode);
    put16(raw + 2, inode->uid);
    put16(raw + 120, inode->uid >> 16);
    put32(raw + 4, (uint32_t)inode->size);
    put32(raw + 12, fs->now); /* the inode changed */
    put32(raw + 16, inode->changed);
    put32(raw + 20, inode->links == 0 ? fs->now : 0);
    put16(raw + 26, inode->links);
    put32(raw + 28, inode->sectors);
    put32(raw + 32, inode->flags);
    put32(raw + 104, inode->attributes);
    if ((inode->mode & MODE_TYPE) == MODE_REGULAR) {
        put32(raw + 108, (uint32_t)(inode->size >> 32));
    }
    for (int i = 0; i < 15; i++) {
        put32(raw + 40 + 4 * i, inode->block[i]);
    }
    return EXT2_OK;
}

/* A new inode, in `parent`'s group if that has a free one. Only its number
 * is taken: write_inode() makes it. */
static enum ext2_result allocate_inode(struct ext2_fs *fs, uint32_t parent, uint16_t mode,
                                       uint32_t uid, struct inode *inode)
{
    for (uint32_t i = 0; i < fs->group_count; i++) {
        const uint32_t group = ((parent - 1) / fs->inodes_per_group + i) % fs->group_count;
        const uint32_t first = group * fs->inodes_per_group + 1;
        if (first > fs->inodes_count) {
            continue;
        }
        const uint32_t rest = fs->inodes_count - first + 1;
        const uint32_t limit = rest < fs->inodes_per_group ? rest : fs->inodes_per_group;
        const uint32_t from = fs->first_inode > first ? fs->first_inode - first : 0;
        uint8_t *d;
        enum ext2_result r = get_descriptor(fs, group, &d);
        if (r != EXT2_OK) {
            return r;
        }
        uint32_t bit = limit;
        if (le16(d + GROUP_FREE_INODES) != 0 && from < limit) {
            r = take_bit(fs, le32(d + GROUP_INODE_BITMAP), from, limit, &bit);
        }
        if (r != EXT2_OK) {
            return r;
        }
        if (bit == limit) {
            continue;
        }
        *inode =
            (struct inode){.number = first + bit, .mode = mode, .uid = uid, .changed = fs->now};
        r = count(fs, group, GROUP_FREE_INODES, -1);
        if (r == EXT2_OK && (mode & MODE_TYPE) == MODE_DIRECTORY) {
            r = count(fs, group, GROUP_DIRECTORIES, 1);
        }
        if (r != EXT2_OK || fs->free_inodes == 0) {
            return r != EXT2_OK ? r : EXT2_CORRUPT;
        }
        fs->free_inodes--;
        return EXT2_OK;
    }
    return EXT2_CORRUPT; /* the count said that there was one */
}

/* An extended attribute block can be shared by inodes: it counts them. */
static enum ext2_result release_attributes(struct ext2_fs *fs, uint32_t block)
{
    enum ext2_result r = check_data_block(fs, block);
    uint8_t *data;
    if (r == EXT2_OK) {
        r = cache_get(fs, block, &data);
    }
    if (r != EXT2_OK) {
        return r;
    }
    const uint32_t users = le32(data + 4);
    if (le32(data) != ATTRIBUTE_MAGIC || users == 0) {
        return EXT2_CORRUPT;
    }
    put32(data + 4, users - 1);
    return users == 1 ? free_block(fs, block) : EXT2_OK;
}

/* Free an inode that no name leads to any more, and what it holds. */
static enum ext2_result free_inode(struct ext2_fs *fs, struct inode *inode)
{
    const uint32_t type = inode->mode & MODE_TYPE;
    enum ext2_result r = EXT2_OK;
    /* A short link's text is where the pointers would be; a device's
     * number too. */
    if (type == MODE_REGULAR || type == MODE_DIRECTORY ||
        (type == MODE_LINK && inode->size >= 60)) {
        r = free_contents(fs, inode);
    }
    if (r == EXT2_OK && inode->attributes != 0) {
        r = release_attributes(fs, inode->attributes);
    }
    if (r != EXT2_OK) {
        return r;
    }
    const struct inode gone = {
        .number = inode->number, .mode = inode->mode, .uid = inode->uid, .changed = fs->now};
    const uint32_t group = (inode->number - 1) / fs->inodes_per_group;
    uint8_t *d;
    r = write_inode(fs, &gone, false);
    if (r == EXT2_OK) {
        r = get_descriptor(fs, group, &d);
    }
    if (r == EXT2_OK) {
        r = clear_bit(fs, le32(d + GROUP_INODE_BITMAP), (inode->number - 1) % fs->inodes_per_group);
    }
    if (r == EXT2_OK) {
        r = count(fs, group, GROUP_FREE_INODES, 1);
    }
    if (r == EXT2_OK && type == MODE_DIRECTORY) {
        r = count(fs, group, GROUP_DIRECTORIES, -1);
    }
    fs->free_inodes++;
    return r;
}

/* ---- Changes: a file's blocks ------------------------------------------------ */

/* The way to a file's block: the pointer in the inode, then an index into
 * the pointers of each level. */
struct way {
    uint32_t root;
    uint32_t index[3];
    int depth;
};

static bool find_way(const struct ext2_fs *fs, uint64_t n, struct way *way)
{
    const uint64_t per = fs->block_size / 4;
    if (n < DIRECT_BLOCKS) {
        *way = (struct way){(uint32_t)n, {0}, 0};
    } else if ((n -= DIRECT_BLOCKS) < per) {
        *way = (struct way){12, {(uint32_t)n}, 1};
    } else if ((n -= per) < per * per) {
        *way = (struct way){13, {(uint32_t)(n / per), (uint32_t)(n % per)}, 2};
    } else if ((n -= per * per) < per * per * per) {
        *way = (struct way){
            14, {(uint32_t)(n / (per * per)), (uint32_t)(n / per % per), (uint32_t)(n % per)}, 3};
    } else {
        return false;
    }
    return true;
}

/* The disk block for the file's block `n`, allocated with the pointers to it
 * if there is none (*made: what it holds is then of no meaning). */
static enum ext2_result map_for_writing(struct ext2_fs *fs, struct inode *inode, uint64_t n,
                                        uint32_t *block, bool *made)
{
    struct way way;
    if (!find_way(fs, n, &way)) {
        return EXT2_TOO_BIG;
    }
    enum ext2_result r;
    uint32_t at = inode->block[way.root];
    *made = at == 0;
    if (at == 0) {
        r = allocate_block(fs, inode, &at);
        if (r != EXT2_OK) {
            return r;
        }
        inode->block[way.root] = at;
    }
    for (int level = 0; level < way.depth; level++) {
        uint8_t *pointers;
        r = check_data_block(fs, at);
        if (r == EXT2_OK) {
            r = *made ? cache_new(fs, at, &pointers) : cache_get(fs, at, &pointers);
        }
        if (r != EXT2_OK) {
            return r;
        }
        uint32_t next = le32(pointers + 4 * way.index[level]);
        *made = next == 0;
        if (next == 0) {
            r = allocate_block(fs, inode, &next);
            if (r == EXT2_OK) {
                r = cache_get(fs, at, &pointers); /* it may have moved */
            }
            if (r != EXT2_OK) {
                return r;
            }
            put32(pointers + 4 * way.index[level], next);
        }
        at = next;
    }
    *block = at;
    return check_data_block(fs, at);
}

/* Put copies in the place of the blocks of pointers to the file's block `n`,
 * so that adding to them shows only once the inode is written. The *count
 * blocks in `old` are to be freed after that. */
static enum ext2_result copy_pointers(struct ext2_fs *fs, struct inode *inode, uint64_t n,
                                      uint32_t old[3], int *count_out)
{
    struct way way;
    *count_out = 0;
    if (!find_way(fs, n, &way)) {
        return EXT2_TOO_BIG;
    }
    uint32_t at = inode->block[way.root], above = 0;
    for (int level = 0; level < way.depth && at != 0; level++) {
        uint8_t *data;
        uint32_t copy;
        enum ext2_result r = check_data_block(fs, at);
        if (r == EXT2_OK) {
            r = allocate_block(fs, inode, &copy);
        }
        if (r == EXT2_OK) {
            r = cache_get(fs, at, &data);
        }
        if (r != EXT2_OK) {
            return r;
        }
        copy_bytes(fs->whole, data, fs->block_size);
        if ((r = cache_new(fs, copy, &data)) != EXT2_OK) {
            return r;
        }
        copy_bytes(data, fs->whole, fs->block_size);
        const uint32_t next = le32(data + 4 * way.index[level]);
        if (level == 0) {
            inode->block[way.root] = copy;
        } else {
            if ((r = cache_get(fs, above, &data)) != EXT2_OK) {
                return r;
            }
            put32(data + 4 * way.index[level - 1], copy);
        }
        inode->sectors -= fs->block_size / EXT2_SECTOR_SIZE; /* the old one's */
        old[(*count_out)++] = at;
        above = copy;
        at = next;
    }
    return EXT2_OK;
}

/* `size` bytes into the file at `offset`: `data`, or zeros if it is NULL.
 * The inode is changed in memory only. */
static enum ext2_result write_range(struct ext2_fs *fs, struct inode *inode, uint64_t offset,
                                    const uint8_t *data, uint32_t size)
{
    const uint32_t per_block = fs->block_size / EXT2_SECTOR_SIZE;
    for (uint32_t done = 0; done < size;) {
        const uint64_t at = offset + done;
        const uint32_t within = (uint32_t)(at % fs->block_size);
        uint32_t chunk = fs->block_size - within;
        if (chunk > size - done) {
            chunk = size - done;
        }
        uint32_t block;
        bool made;
        const enum ext2_result r = map_for_writing(fs, inode, at / fs->block_size, &block, &made);
        if (r != EXT2_OK) {
            return r;
        }
        const uint64_t lba = (uint64_t)block * per_block;
        if (made || at - within >= inode->size) { /* nothing of the file is there */
            zero_bytes(fs->whole, fs->block_size);
        } else if (chunk < fs->block_size && !read_sectors(fs, lba, per_block, fs->whole)) {
            return EXT2_IO_ERROR;
        }
        if (data != NULL) {
            copy_bytes(fs->whole + within, data + done, chunk);
        } else {
            zero_bytes(fs->whole + within, chunk);
        }
        cache_forget(fs, block);
        if (!fs->device.write(fs->device.context, lba, per_block, fs->whole)) {
            return EXT2_IO_ERROR;
        }
        done += chunk;
    }
    return EXT2_OK;
}

/* Whether there is room for `size` bytes more, their pointers included. */
static bool room_for(const struct ext2_fs *fs, uint32_t size)
{
    if (size == 0) {
        return true;
    }
    const uint32_t blocks = size / fs->block_size + 2, per = fs->block_size / 4;
    const uint32_t needed = blocks + blocks / per + 2 + blocks / per / per + 2 + 1;
    return needed <= fs->free_blocks;
}

/* ---- Changes: directories ------------------------------------------------------ */

/* Split `path` into its directory's inode and its last name. */
static enum ext2_result resolve_parent(struct ext2_fs *fs, const char *path, struct inode *parent,
                                       char name[NAME_MAX + 1], uint32_t *length)
{
    enum ext2_result r = read_inode(fs, EXT2_ROOT_INODE, parent);
    name[0] = '\0';
    for (*length = 0; r == EXT2_OK;) {
        while (*path == '/') {
            path++;
        }
        if (*path == '\0') {
            const bool dots = name[0] == '.' && (*length == 1 || (*length == 2 && name[1] == '.'));
            return *length == 0 || dots ? EXT2_BAD_NAME : EXT2_OK;
        }
        if (*length > 0) { /* the name before this one is a directory */
            struct find f = {name, *length, 0};
            r = each_entry(fs, parent, find_entry, &f);
            if (r == EXT2_OK) {
                r = f.found == 0 ? EXT2_NOT_FOUND : read_inode(fs, f.found, parent);
            }
            if (r != EXT2_OK) {
                return r;
            }
        }
        for (*length = 0; path[*length] != '\0' && path[*length] != '/'; (*length)++) {
            if (*length == NAME_MAX) {
                return EXT2_BAD_NAME;
            }
            name[*length] = path[*length];
        }
        name[*length] = '\0';
        path += *length;
    }
    return r;
}

/* What `name` in `parent` is; EXT2_NOT_FOUND if nothing. */
static enum ext2_result find_name(struct ext2_fs *fs, const struct inode *parent, const char *name,
                                  uint32_t length, struct inode *inode)
{
    struct find f = {name, length, 0};
    const enum ext2_result r = each_entry(fs, parent, find_entry, &f);
    if (r != EXT2_OK) {
        return r;
    }
    return f.found == 0 ? EXT2_NOT_FOUND : read_inode(fs, f.found, inode);
}

/* Bytes a directory entry takes for a name of `length`. */
static uint32_t entry_size(uint32_t length)
{
    return (8 + length + 3) & ~3u;
}

static void put_entry(const struct ext2_fs *fs, uint8_t *e, uint32_t inode, uint32_t record,
                      const char *name, uint32_t length, bool directory)
{
    put32(e, inode);
    put16(e + 4, record);
    e[6] = (uint8_t)length;
    e[7] = !fs->typed_entries ? 0 : directory ? 2 : 1;
    copy_bytes(e + 8, (const uint8_t *)name, length);
}

/* The entry at `at` of a directory's block; false if it cannot be one. */
static bool entry_fits(const struct ext2_fs *fs, const uint8_t *data, uint32_t at, uint32_t *record,
                       uint32_t *used)
{
    if (at + 8 > fs->block_size) {
        return false;
    }
    const uint8_t *e = data + at;
    *record = le16(e + 4);
    *used = le32(e) == 0 ? 0 : entry_size(e[6]);
    return *record >= 8 && *record % 4 == 0 && at + *record <= fs->block_size && *used <= *record;
}

/* Block `n` of a directory, in the cache. */
static enum ext2_result directory_block(struct ext2_fs *fs, const struct inode *directory,
                                        uint64_t n, uint8_t **data)
{
    uint32_t block;
    enum ext2_result r = map(fs, directory, n, &block);
    if (r == EXT2_OK) {
        r = check_data_block(fs, block);
    }
    return r == EXT2_OK ? cache_get(fs, block, data) : r;
}

/* Put a name into `directory`: behind an entry with room after it, or in a
 * new block. The directory's inode is changed in memory only. */
static enum ext2_result add_entry(struct ext2_fs *fs, struct inode *directory, const char *name,
                                  uint32_t length, const struct inode *inode)
{
    const uint32_t need = entry_size(length);
    const bool is_directory = (inode->mode & MODE_TYPE) == MODE_DIRECTORY;
    const uint64_t blocks = directory->size / fs->block_size;
    uint8_t *data;
    enum ext2_result r;
    for (uint64_t n = 0; n < blocks; n++) {
        if ((r = directory_block(fs, directory, n, &data)) != EXT2_OK) {
            return r;
        }
        for (uint32_t at = 0, record, used; at < fs->block_size; at += record) {
            if (!entry_fits(fs, data, at, &record, &used)) {
                return EXT2_CORRUPT;
            }
            if (record - used >= need) {
                if (used != 0) {
                    put16(data + at + 4, used);
                }
                put_entry(fs, data + at + used, inode->number, record - used, name, length,
                          is_directory);
                return EXT2_OK;
            }
        }
    }
    uint32_t block;
    bool made;
    r = map_for_writing(fs, directory, blocks, &block, &made);
    if (r == EXT2_OK) {
        r = cache_new(fs, block, &data);
    }
    if (r != EXT2_OK) {
        return r;
    }
    put_entry(fs, data, inode->number, fs->block_size, name, length, is_directory);
    directory->size = (blocks + 1) * fs->block_size;
    return EXT2_OK;
}

/* Take `name` out of `directory`: the entry before it takes its room. */
static enum ext2_result remove_entry(struct ext2_fs *fs, const struct inode *directory,
                                     const char *name, uint32_t length)
{
    const uint64_t blocks = directory->size / fs->block_size;
    for (uint64_t n = 0; n < blocks; n++) {
        uint8_t *data;
        const enum ext2_result r = directory_block(fs, directory, n, &data);
        if (r != EXT2_OK) {
            return r;
        }
        uint32_t before = 0;
        for (uint32_t at = 0, record, used; at < fs->block_size; before = at, at += record) {
            if (!entry_fits(fs, data, at, &record, &used)) {
                return EXT2_CORRUPT;
            }
            uint32_t same = 0;
            while (used != 0 && data[at + 6] == length && same < length &&
                   data[at + 8 + same] == (uint8_t)name[same]) {
                same++;
            }
            if (same != length) {
                continue;
            }
            if (at == 0) {
                put32(data, 0);
            } else {
                put16(data + before + 4, le16(data + before + 4) + record);
            }
            return EXT2_OK;
        }
    }
    return EXT2_CORRUPT; /* it was found a moment ago */
}

static bool any_entry(struct ext2_fs *fs, void *context, const char *name, uint32_t inode,
                      uint8_t type)
{
    (void)fs;
    (void)name;
    (void)inode;
    (void)type;
    *(bool *)context = true;
    return true;
}

/* ---- Changes ----------------------------------------------------------------- */

/* Whether the volume and `inode` may change. */
static bool may_change(const struct ext2_fs *fs, const struct inode *inode)
{
    return fs->writable && (inode->flags & (FLAG_IMMUTABLE | FLAG_APPEND_ONLY)) == 0;
}

/* Whether `parent` can take one more name, of a new file with `size` bytes. */
static enum ext2_result may_add(const struct ext2_fs *fs, const struct inode *parent, uint32_t size)
{
    if (!may_change(fs, parent)) {
        return EXT2_READ_ONLY;
    }
    if (parent->size % fs->block_size != 0 || parent->size > DIRECTORY_MAX_SIZE) {
        return EXT2_CORRUPT;
    }
    /* A new block for the directory, and the pointers to it. */
    return fs->free_inodes == 0 || size > UINT32_MAX - 8 * fs->block_size ||
                   !room_for(fs, size + 4 * fs->block_size)
               ? EXT2_FULL
               : EXT2_OK;
}

/* Name the new `inode`, which is written already, in `parent`. */
static enum ext2_result publish(struct ext2_fs *fs, struct inode *parent, const char *name,
                                uint32_t length, const struct inode *inode)
{
    enum ext2_result r = sync(fs);
    if (r == EXT2_OK) {
        r = add_entry(fs, parent, name, length, inode);
    }
    if (r == EXT2_OK) {
        parent->flags &= ~FLAG_INDEXED;
        parent->changed = fs->now;
        r = write_inode(fs, parent, false);
    }
    return r;
}

enum ext2_result ext2_write(struct ext2_fs *fs, const char *path, const void *data, uint32_t size,
                            bool append, uint32_t uid)
{
    struct inode parent, inode;
    char name[NAME_MAX + 1];
    uint32_t length;
    enum ext2_result r = resolve_parent(fs, path, &parent, name, &length);
    if (r != EXT2_OK) {
        return r;
    }
    if (size > FILE_SIZE_LIMIT) {
        return EXT2_TOO_BIG;
    }
    r = find_name(fs, &parent, name, length, &inode);
    if (r == EXT2_NOT_FOUND) {
        r = may_add(fs, &parent, size);
        if (r != EXT2_OK || (r = begin(fs)) != EXT2_OK) {
            return r;
        }
        r = allocate_inode(fs, parent.number, MODE_REGULAR | 0644, uid, &inode);
        if (r == EXT2_OK) {
            r = write_range(fs, &inode, 0, data, size);
        }
        if (r == EXT2_OK) {
            inode.links = 1;
            inode.size = size;
            r = write_inode(fs, &inode, true);
        }
        return end(fs, r == EXT2_OK ? publish(fs, &parent, name, length, &inode) : r);
    }
    if (r != EXT2_OK) {
        return r;
    }
    if (append) {
        return ext2_write_at(fs, path, inode.size, data, size);
    }
    if ((inode.mode & MODE_TYPE) != MODE_REGULAR) {
        return (inode.mode & MODE_TYPE) == MODE_DIRECTORY ? EXT2_IS_DIRECTORY : EXT2_UNSUPPORTED;
    }
    if (!may_change(fs, &inode)) {
        return EXT2_READ_ONLY;
    }
    if (!room_for(fs, size)) {
        return EXT2_FULL;
    }
    if ((r = begin(fs)) != EXT2_OK) {
        return r;
    }
    /* The new contents next to the old, then the inode to them at once. */
    const struct inode old = inode;
    inode.sectors = old.attributes != 0 ? fs->block_size / EXT2_SECTOR_SIZE : 0;
    for (int i = 0; i < 15; i++) {
        inode.block[i] = 0;
    }
    inode.size = size;
    inode.changed = fs->now;
    r = write_range(fs, &inode, 0, data, size);
    if (r == EXT2_OK) {
        r = sync(fs);
    }
    if (r == EXT2_OK) {
        r = write_inode(fs, &inode, false);
    }
    if (r == EXT2_OK) {
        r = sync(fs);
    }
    return end(fs, r == EXT2_OK ? free_contents(fs, &old) : r);
}

enum ext2_result ext2_write_at(struct ext2_fs *fs, const char *path, uint64_t offset,
                               const void *data, uint32_t size)
{
    struct inode inode;
    enum ext2_result r = resolve(fs, path, &inode);
    if (r != EXT2_OK) {
        return r;
    }
    if ((inode.mode & MODE_TYPE) != MODE_REGULAR) {
        return (inode.mode & MODE_TYPE) == MODE_DIRECTORY ? EXT2_IS_DIRECTORY : EXT2_UNSUPPORTED;
    }
    if (!may_change(fs, &inode)) {
        return EXT2_READ_ONLY;
    }
    if (size == 0) {
        return EXT2_OK;
    }
    if (inode.size > FILE_SIZE_LIMIT || offset > FILE_SIZE_LIMIT ||
        size > FILE_SIZE_LIMIT - offset) {
        return EXT2_TOO_BIG;
    }
    if (!room_for(fs, size + 3 * fs->block_size)) { /* and copies of pointers */
        return EXT2_FULL;
    }
    /* What the last block holds after the old end is of no meaning, and is
     * about to be in the file: zeros, up to `offset`. */
    uint32_t gap = 0;
    if (offset > inode.size && inode.size % fs->block_size != 0) {
        uint32_t last;
        if ((r = map(fs, &inode, inode.size / fs->block_size, &last)) != EXT2_OK) {
            return r;
        }
        if (last != 0) {
            gap = fs->block_size - (uint32_t)(inode.size % fs->block_size);
            gap = offset - inode.size < gap ? (uint32_t)(offset - inode.size) : gap;
        }
    }
    if ((r = begin(fs)) != EXT2_OK) {
        return r;
    }
    uint32_t old[3];
    int old_count = 0;
    r = write_range(fs, &inode, inode.size, NULL, gap);
    if (r == EXT2_OK && offset >= inode.size) {
        r = copy_pointers(fs, &inode, offset / fs->block_size, old, &old_count);
    }
    if (r == EXT2_OK) {
        r = write_range(fs, &inode, offset, data, size);
    }
    if (r == EXT2_OK) {
        r = sync(fs);
    }
    if (r == EXT2_OK) {
        inode.size = offset + size > inode.size ? offset + size : inode.size;
        inode.changed = fs->now;
        r = write_inode(fs, &inode, false);
    }
    if (r == EXT2_OK && old_count > 0) {
        r = sync(fs);
    }
    for (int i = 0; i < old_count && r == EXT2_OK; i++) {
        r = free_block(fs, old[i]);
    }
    return end(fs, r);
}

enum ext2_result ext2_mkdir(struct ext2_fs *fs, const char *path, uint32_t uid)
{
    struct inode parent, inode;
    char name[NAME_MAX + 1];
    uint32_t length;
    enum ext2_result r = resolve_parent(fs, path, &parent, name, &length);
    if (r != EXT2_OK) {
        return r == EXT2_BAD_NAME && length == 0 ? EXT2_EXISTS : r; /* the root */
    }
    r = find_name(fs, &parent, name, length, &inode);
    if (r != EXT2_NOT_FOUND) {
        return r == EXT2_OK ? EXT2_EXISTS : r;
    }
    if ((r = may_add(fs, &parent, fs->block_size)) != EXT2_OK) {
        return r;
    }
    if (parent.links >= LINKS_MAX) {
        return EXT2_FULL;
    }
    if ((r = begin(fs)) != EXT2_OK) {
        return r;
    }
    uint32_t block;
    bool made;
    uint8_t *data;
    r = allocate_inode(fs, parent.number, MODE_DIRECTORY | 0755, uid, &inode);
    if (r == EXT2_OK) {
        r = map_for_writing(fs, &inode, 0, &block, &made);
    }
    if (r == EXT2_OK) {
        r = cache_new(fs, block, &data);
    }
    if (r == EXT2_OK) {
        put_entry(fs, data, inode.number, 12, ".", 1, true);
        put_entry(fs, data + 12, parent.number, fs->block_size - 12, "..", 2, true);
        inode.links = 2; /* its name and its "." */
        inode.size = fs->block_size;
        r = write_inode(fs, &inode, true);
    }
    if (r == EXT2_OK) {
        parent.links++; /* the ".." */
        r = publish(fs, &parent, name, length, &inode);
    }
    return end(fs, r);
}

enum ext2_result ext2_remove(struct ext2_fs *fs, const char *path)
{
    struct inode parent, inode;
    char name[NAME_MAX + 1];
    uint32_t length;
    enum ext2_result r = resolve_parent(fs, path, &parent, name, &length);
    if (r == EXT2_OK) {
        r = find_name(fs, &parent, name, length, &inode);
    }
    if (r != EXT2_OK) {
        return r;
    }
    const bool directory = (inode.mode & MODE_TYPE) == MODE_DIRECTORY;
    if (directory) {
        bool any = false;
        r = each_entry(fs, &inode, any_entry, &any);
        if (r != EXT2_OK || any) {
            return r != EXT2_OK ? r : EXT2_NOT_EMPTY;
        }
    }
    if (!may_change(fs, &parent) || !may_change(fs, &inode)) {
        return EXT2_READ_ONLY;
    }
    /* The parent's entry leads to an inode in use, and not to itself. */
    if (inode.number < fs->first_inode || inode.number == parent.number || inode.links == 0 ||
        (directory && parent.links < 3)) {
        return EXT2_CORRUPT;
    }
    if ((r = begin(fs)) != EXT2_OK) {
        return r;
    }
    r = remove_entry(fs, &parent, name, length);
    if (r == EXT2_OK) {
        parent.links = (uint16_t)(parent.links - (directory ? 1 : 0));
        parent.flags &= ~FLAG_INDEXED;
        parent.changed = fs->now;
        r = write_inode(fs, &parent, false);
    }
    if (r == EXT2_OK) {
        r = sync(fs);
    }
    if (r == EXT2_OK && !directory && inode.links > 1) {
        inode.links--;
        return end(fs, write_inode(fs, &inode, false));
    }
    return end(fs, r == EXT2_OK ? free_inode(fs, &inode) : r);
}

enum ext2_result ext2_set_owner(struct ext2_fs *fs, const char *path, uint32_t uid, uint16_t mode)
{
    struct inode inode;
    enum ext2_result r = resolve(fs, path, &inode);
    if (r != EXT2_OK) {
        return r;
    }
    if (!may_change(fs, &inode)) {
        return EXT2_READ_ONLY;
    }
    if ((r = begin(fs)) != EXT2_OK) {
        return r;
    }
    inode.uid = uid;
    inode.mode = (uint16_t)((inode.mode & MODE_TYPE) | (mode & 07777));
    return end(fs, write_inode(fs, &inode, false));
}

const char *ext2_result_name(enum ext2_result result)
{
    switch (result) {
    case EXT2_OK:
        return "no error";
    case EXT2_IO_ERROR:
        return "disk error";
    case EXT2_NOT_EXT2:
        return "not ext2";
    case EXT2_UNSUPPORTED:
        return "unsupported ext2 features";
    case EXT2_NOT_FOUND:
        return "not found";
    case EXT2_NOT_DIRECTORY:
        return "not a directory";
    case EXT2_IS_DIRECTORY:
        return "is a directory";
    case EXT2_CORRUPT:
        return "damaged file system";
    case EXT2_READ_ONLY:
        return "read-only";
    case EXT2_EXISTS:
        return "already exists";
    case EXT2_NOT_EMPTY:
        return "directory not empty";
    case EXT2_BAD_NAME:
        return "invalid name";
    case EXT2_FULL:
        return "no space left";
    case EXT2_TOO_BIG:
        return "file too large";
    }
    return "unknown error";
}
