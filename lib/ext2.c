/*
 * lib/ext2.c - Reading an ext2 file system. See ext2.h.
 *
 * Only fs->block holds a whole block (a directory's, or a file's data);
 * inodes, group descriptors and indirect block entries are read a sector
 * at a time into local buffers, so a lookup can run while a directory
 * block is in fs->block.
 */
#include "lib/ext2.h"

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

/* The fields of an inode this driver uses (its first 128 bytes). */
struct inode {
    uint16_t mode;
    uint32_t uid;
    uint64_t size;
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
    if (!read_sectors(fs, offset / EXT2_SECTOR_SIZE, 1, sector)) {
        return EXT2_IO_ERROR;
    }
    uint8_t *bytes = out;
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
    const uint32_t per_block = fs->block_size / EXT2_SECTOR_SIZE;
    return read_sectors(fs, (uint64_t)block * per_block, per_block, fs->block) ? EXT2_OK
                                                                               : EXT2_IO_ERROR;
}

enum ext2_result ext2_mount(struct ext2_fs *fs, const struct ext2_device *device)
{
    fs->device = *device;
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
    const uint32_t first_data_block = le32(sb + 20);
    const uint32_t blocks_per_group = le32(sb + 32);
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
    return EXT2_OK;
}

static enum ext2_result read_inode(struct ext2_fs *fs, uint32_t number, struct inode *inode)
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
    enum ext2_result r =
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
    uint8_t raw[128];
    r = read_small(fs, (uint64_t)table * fs->block_size + (uint64_t)index * fs->inode_size, raw,
                   sizeof raw);
    if (r != EXT2_OK) {
        return r;
    }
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
    }
    return "unknown error";
}
