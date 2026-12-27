/*
 * lib/fs/ext2.h - An ext2 file system: reading, and changing.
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
 * Changes: files written whole, added to or written in the middle, made and
 * removed; directories made and removed; owners and permission bits. ext2
 * has no journal, so the order of the writes is what protects it: what a
 * change allocates and writes reaches the disk before the inode or the
 * directory entry that points to it, and what it frees is freed after. A
 * change cut short leaves a file as it was or as it was to be (writing over
 * a file's middle excepted), and the volume marked as not clean: like one
 * that was so before, it is then read-only until e2fsck has been over it,
 * which also finds the space that was in use for nothing.
 *
 * A volume is read-only too if it has features that writing would have to
 * keep up and this driver does not know.
 *
 * Pure code over a block device, like lib/fs/fat.c, so the host unit tests
 * run it on images made by mke2fs.
 */
#ifndef AUREON_LIB_EXT2_H
#define AUREON_LIB_EXT2_H

#include <stdbool.h>
#include <stdint.h>

#define EXT2_SECTOR_SIZE 512
#define EXT2_BLOCK_MAX   4096
#define EXT2_ROOT_INODE  2
#define EXT2_CACHE_SIZE  8 /* blocks of bitmaps, inodes, directories and pointers */

struct ext2_device {
    void *context;
    bool (*read)(void *context, uint64_t lba, uint32_t count, void *buffer);
    uint64_t sectors;
    /* NULL: read-only. */
    bool (*write)(void *context, uint64_t lba, uint32_t count, const void *buffer);
    bool (*flush)(void *context); /* NULL: the device has no cache of its own */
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
    EXT2_READ_ONLY,     /* the volume (see above), or a file marked immutable */
    EXT2_EXISTS,
    EXT2_NOT_EMPTY, /* removing a directory with something in it */
    EXT2_BAD_NAME,
    EXT2_FULL,
    EXT2_TOO_BIG, /* past 2 GiB */
};

/* A block that is changed in memory before it is written. */
struct ext2_cached {
    uint32_t block; /* 0: none */
    bool dirty;
    uint64_t used; /* fs->cache_clock when it was last */
    uint8_t data[EXT2_BLOCK_MAX];
};

struct ext2_fs {
    struct ext2_device device;
    uint32_t block_size;
    uint32_t blocks_count;
    uint32_t first_data_block;
    uint32_t blocks_per_group;
    uint32_t free_blocks;
    uint32_t free_inodes;
    uint32_t first_inode; /* the first that is not reserved */
    uint32_t inodes_count;
    uint32_t inodes_per_group;
    uint32_t group_count;
    uint32_t inode_size;
    uint32_t first_descriptor_block; /* the group descriptor table's */
    char label[17];
    uint8_t block[EXT2_BLOCK_MAX]; /* scratch for one block */

    /* For changes. */
    bool writable;
    bool clean;                           /* as the superblock said at mount */
    bool typed_entries;                   /* directory entries say what they name */
    uint32_t now;                         /* seconds since 1970, set by the caller */
    uint32_t next_block;                  /* where to look for a free one */
    uint8_t superblock[EXT2_SECTOR_SIZE]; /* its first sector */
    uint8_t whole[EXT2_BLOCK_MAX];        /* scratch for a block of a file's data */
    uint64_t cache_clock;
    struct ext2_cached cache[EXT2_CACHE_SIZE];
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

/* What `uid` owns, in blocks: the contents, and for each file or directory its
 * share of the volume too (blocks per inode), so that the inodes cannot be
 * used up by files with nothing in them. Reads every inode table. */
enum ext2_result ext2_owned_blocks(struct ext2_fs *fs, uint32_t uid, uint64_t *blocks);

/* Read up to `size` bytes of file `path` from `offset`; *done gets how
 * many were read (fewer at the end of the file). */
enum ext2_result ext2_read(struct ext2_fs *fs, const char *path, uint64_t offset, void *buffer,
                           uint32_t size, uint32_t *done);

/* Replace the contents of the file `path`, or add to its end. One that is
 * missing is made: `uid`'s, with the permission bits 0644. */
enum ext2_result ext2_write(struct ext2_fs *fs, const char *path, const void *data, uint32_t size,
                            bool append, uint32_t uid);

/* Write over what is at `offset` of a file that exists, growing it; a gap
 * after its old end becomes a hole, which reads as zeros. */
enum ext2_result ext2_write_at(struct ext2_fs *fs, const char *path, uint64_t offset,
                               const void *data, uint32_t size);

/* A new directory, `uid`'s, with the permission bits 0755. */
enum ext2_result ext2_mkdir(struct ext2_fs *fs, const char *path, uint32_t uid);

/* Remove a file (one name of it, if it has several), a link or an empty
 * directory. */
enum ext2_result ext2_remove(struct ext2_fs *fs, const char *path);

/* Set the owner and the permission bits. */
enum ext2_result ext2_set_owner(struct ext2_fs *fs, const char *path, uint32_t uid, uint16_t mode);

const char *ext2_result_name(enum ext2_result result);

#endif /* AUREON_LIB_EXT2_H */
