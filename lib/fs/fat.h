/*
 * lib/fs/fat.h - The FAT32 filesystem: formatting, reading and writing, with
 * long file names.
 *
 * The disk is reached through a struct fat_device of 512-byte sectors, so
 * the same code runs on the kernel's SATA disk and, in the host-side unit
 * tests (tests/unit/test_fat.c), on an image in memory.
 *
 * Paths are relative to the filesystem's root, with '/' between names
 * ("docs/notes.txt"; a leading '/' is allowed, "" is the root). Names are
 * matched without regard to case, as on other systems that read FAT. Any
 * name of 1 to FAT_NAME_MAX printable ASCII characters other than
 * \ / : * ? " < > | is allowed; names that are not plain upper-case 8.3
 * names get long-name entries, and a generated short name (NAME~1.TXT).
 *
 * FAT_CACHE_SECTORS sectors are cached. Changes collect in the cache and
 * are all written before fat_write(), fat_mkdir() and fat_remove() return,
 * so the disk is consistent after every call. Only one call may run at a
 * time on a given filesystem.
 */
#ifndef AUREON_LIB_FAT_H
#define AUREON_LIB_FAT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define FAT_SECTOR_SIZE   512
#define FAT_CACHE_SECTORS 16
#define FAT_NAME_MAX      255

struct fat_device {
    void *context;
    bool (*read)(void *context, uint64_t lba, uint32_t count, void *buffer);
    bool (*write)(void *context, uint64_t lba, uint32_t count, const void *buffer);
    uint64_t sectors;
    /* Every write so far onto the medium, past the disk's own cache, before
     * any later one. NULL: the device keeps none. */
    bool (*flush)(void *context);
};

enum fat_result {
    FAT_OK = 0,
    FAT_IO_ERROR,      /* the device failed */
    FAT_NOT_FAT,       /* mount: not a FAT12, FAT16 or FAT32 filesystem */
    FAT_TOO_SMALL,     /* format: under FAT32's minimum (about 33 MiB) */
    FAT_NOT_FOUND,     /* no such file or directory */
    FAT_EXISTS,        /* already exists */
    FAT_NOT_DIRECTORY, /* a path component, or the target, is a file */
    FAT_IS_DIRECTORY,  /* a file was needed */
    FAT_NOT_EMPTY,     /* a directory with entries */
    FAT_BAD_NAME,      /* not a valid name */
    FAT_FULL,          /* no free cluster left */
    FAT_CORRUPT,       /* a cluster chain points outside the disk */
};

/* The root of a FAT12 or FAT16 volume: a fixed area, not a cluster. */
#define FAT_FIXED_ROOT 1u

struct fat_fs {
    struct fat_device device;
    uint32_t sectors_per_cluster;
    uint32_t reserved_sectors;
    uint32_t fat_count;
    uint32_t fat_sectors;  /* per FAT */
    uint32_t root_cluster; /* FAT12/16: FAT_FIXED_ROOT, the root is not in a cluster */
    uint32_t type;         /* 12, 16 or 32 */
    uint64_t root_start;   /* FAT12/16: the root directory's first sector */
    uint32_t root_entries; /* FAT12/16: how many entries it holds */
    uint64_t data_start;   /* sector of cluster 2 */
    uint32_t cluster_count;
    uint32_t next_free; /* where the next search for a free cluster starts */
    /* FAT16/32: the volume's "cleanly unmounted" bit was off at mount (a
     * change was cut short, by a crash or loss of power). It stays off
     * until fat_check() repairs the volume. Always false for FAT12. */
    bool mounted_dirty;
    char label[12];
    /* The sector cache, and the sector the last load() or claim() gave. */
    struct fat_cached_sector {
        uint64_t lba;
        bool valid, dirty;
        uint32_t last_used;
        uint8_t data[FAT_SECTOR_SIZE];
    } cached[FAT_CACHE_SECTORS];
    bool unflushed; /* written to the device since its last flush */
    uint32_t cache_clock;
    struct fat_cached_sector *current;
    uint8_t *cache; /* current->data */
};

struct fat_stat {
    bool directory;
    uint32_t size; /* bytes, for files */
};

/* Called by fat_list() for each entry ("." and ".." left out). */
typedef void (*fat_list_fn)(void *context, const char *name, bool directory, uint32_t size);

/* Write an empty FAT32 filesystem over the whole device, named `label`
 * (up to 11 characters; upper-cased). */
enum fat_result fat_format(const struct fat_device *device, const char *label);

/* Check the device holds FAT32 and set `fs` up to use it. */
enum fat_result fat_mount(struct fat_fs *fs, const struct fat_device *device);

enum fat_result fat_stat(struct fat_fs *fs, const char *path, struct fat_stat *stat);

/* List directory `path` in on-disk order. */
enum fat_result fat_list(struct fat_fs *fs, const char *path, fat_list_fn callback, void *context);

/* Read up to `size` bytes of file `path` from `offset`; *done gets how
 * many were read (fewer at the end of the file). */
enum fat_result fat_read(struct fat_fs *fs, const char *path, uint32_t offset, void *buffer,
                         uint32_t size, uint32_t *done);

/* Replace file `path`'s contents with `size` bytes, or add them at its end;
 * the file is made if it does not exist (its directory must). */
enum fat_result fat_write(struct fat_fs *fs, const char *path, const void *data, uint32_t size,
                          bool append);

/* Write `size` bytes at `offset` of file `path`, which must exist, in place:
 * cut short, its old bytes there may be partly the new ones. A gap past its
 * end is filled with zeros. */
enum fat_result fat_write_at(struct fat_fs *fs, const char *path, uint32_t offset, const void *data,
                             uint32_t size);

/* Make a directory; its parent must exist. */
enum fat_result fat_mkdir(struct fat_fs *fs, const char *path);

/* Remove a file, or an empty directory. Not the root. */
enum fat_result fat_remove(struct fat_fs *fs, const char *path);

/* Free clusters, counted from the FAT, and the bytes in a cluster. */
enum fat_result fat_free_clusters(struct fat_fs *fs, uint32_t *free_clusters);
uint32_t fat_cluster_bytes(const struct fat_fs *fs);

/* The clusters that directory `path` and all below it take, directories
 * included. `queue` is room for FAT_TREE_QUEUE cluster numbers; FAT_FULL if
 * more directories than that wait to be read, FAT_CORRUPT if the chains add
 * up to more than the disk. */
#define FAT_TREE_QUEUE 1024
enum fat_result fat_tree_clusters(struct fat_fs *fs, const char *path, uint32_t *queue,
                                  uint32_t *clusters);

/* A short description of a result, such as "no such file or directory". */
const char *fat_result_name(enum fat_result result);

/* ---- Checking (fsck) ---------------------------------------------------- */

struct fat_check {
    uint32_t files, directories;
    uint32_t used_clusters;   /* reached from the root */
    uint32_t lost_clusters;   /* marked used in the FAT, but reached from nothing */
    uint32_t cross_links;     /* clusters two chains (or a loop) share */
    uint32_t bad_chains;      /* chains that leave the disk or run into a free cluster */
    uint32_t size_mismatches; /* files whose size and chain length disagree */
    bool incomplete;          /* a directory was not read: lost clusters not looked for */
};

/* Called for each problem fat_check() finds: what, and the entry's name
 * ("" for lost clusters). */
typedef void (*fat_problem_fn)(void *context, const char *problem, const char *name);

/* The bytes of memory fat_check() needs for `fs`. */
size_t fat_check_memory(const struct fat_fs *fs);

/*
 * Check the filesystem: follow every directory from the root and every
 * file's cluster chain, then look for clusters the FAT marks used that
 * nothing reached. With `fix_lost`, those are freed. `memory` is
 * fat_check_memory() bytes. `problem` may be NULL.
 */
enum fat_result fat_check(struct fat_fs *fs, void *memory, bool fix_lost, struct fat_check *report,
                          fat_problem_fn problem, void *context);

#endif /* AUREON_LIB_FAT_H */
