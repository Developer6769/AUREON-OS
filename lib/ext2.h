/*
 * lib/ext2.h - Reading an ext2 file system (read-only).
 *
 * Revision 0 and 1 volumes with 1, 2 or 4 KiB blocks; files through the
 * direct and the single, double and triple indirect blocks; directories
 * read linearly (an htree index is ignored, its blocks still hold plain
 * entries). Volumes with incompatible features other than "filetype"
 * (extents, 64-bit, compression, a journal to replay) are refused. Every
 * number read from the disk is checked before it is used: a damaged or
 * crafted volume gives EXT2_CORRUPT, never a read outside a buffer
 * (tests/unit/test_ext2.c fuzzes it).
 *
 * Pure code over a block device, like lib/fat.c, so the host unit tests
 * run it on images made by mke2fs.
 */
#ifndef AUREON_LIB_EXT2_H
#define AUREON_LIB_EXT2_H

#include <stdbool.h>
#include <stdint.h>

#define EXT2_SECTOR_SIZE 512
#define EXT2_BLOCK_MAX   4096
#define EXT2_ROOT_INODE  2

struct ext2_device {
    void *context;
    bool (*read)(void *context, uint64_t lba, uint32_t count, void *buffer);
    uint64_t sectors;
};

enum ext2_result {
    EXT2_OK = 0,
    EXT2_IO_ERROR,      /* the device failed */
    EXT2_NOT_EXT2,      /* mount: no ext2 superblock */
    EXT2_UNSUPPORTED,   /* mount: features this driver cannot read */
    EXT2_NOT_FOUND,     /* no such file or directory */
    EXT2_NOT_DIRECTORY, /* a path component, or the target, is a file */
    EXT2_IS_DIRECTORY,  /* a file was needed */
    EXT2_CORRUPT,       /* a number on the disk is out of range */
};

struct ext2_fs {
    struct ext2_device device;
    uint32_t block_size;
    uint32_t blocks_count;
    uint32_t free_blocks; /* at mount */
    uint32_t inodes_count;
    uint32_t inodes_per_group;
    uint32_t group_count;
    uint32_t inode_size;
    uint32_t first_descriptor_block; /* the group descriptor table's */
    char label[17];
    uint8_t block[EXT2_BLOCK_MAX]; /* scratch for one block */
};

struct ext2_stat {
    bool directory;
    uint64_t size; /* bytes */
    uint32_t uid;
    uint16_t mode; /* permission bits */
};

/* Called by ext2_list() for each entry ("." and ".." left out). */
typedef void (*ext2_list_fn)(void *context, const char *name, bool directory, uint64_t size);

/* Check the device holds ext2 and set `fs` up to read it. */
enum ext2_result ext2_mount(struct ext2_fs *fs, const struct ext2_device *device);

/* `path` is absolute within the volume ("/" is its root). */
enum ext2_result ext2_stat(struct ext2_fs *fs, const char *path, struct ext2_stat *stat);
enum ext2_result ext2_list(struct ext2_fs *fs, const char *path, ext2_list_fn callback,
                           void *context);

/* Read up to `size` bytes of file `path` from `offset`; *done gets how
 * many were read (fewer at the end of the file). */
enum ext2_result ext2_read(struct ext2_fs *fs, const char *path, uint64_t offset, void *buffer,
                           uint32_t size, uint32_t *done);

const char *ext2_result_name(enum ext2_result result);

#endif /* AUREON_LIB_EXT2_H */
