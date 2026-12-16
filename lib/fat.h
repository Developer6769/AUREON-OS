/*
 * lib/fat.h - The FAT32 filesystem: formatting, reading and writing, with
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
};

enum fat_result {
    FAT_OK = 0,
    FAT_IO_ERROR,      /* the device failed */
    FAT_NOT_FAT,       /* mount: not a FAT32 filesystem */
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

struct fat_fs {
    struct fat_device device;
    uint32_t sectors_per_cluster;
    uint32_t reserved_sectors;
    uint32_t fat_count;
    uint32_t fat_sectors; /* per FAT */
    uint32_t root_cluster;
    uint64_t data_start; /* sector of cluster 2 */
    uint32_t cluster_count;
    uint32_t next_free; /* where the next search for a free cluster starts */
    char label[12];
    /* The sector cache, and the sector the last load() or claim() gave. */
    struct fat_cached_sector {
        uint64_t lba;
        bool valid, dirty;
        uint32_t last_used;
        uint8_t data[FAT_SECTOR_SIZE];
    } cached[FAT_CACHE_SECTORS];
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

/* Make a directory; its parent must exist. */
enum fat_result fat_mkdir(struct fat_fs *fs, const char *path);

/* Remove a file, or an empty directory. Not the root. */
enum fat_result fat_remove(struct fat_fs *fs, const char *path);

/* Free clusters, counted from the FAT, and the bytes in a cluster. */
enum fat_result fat_free_clusters(struct fat_fs *fs, uint32_t *free_clusters);
uint32_t fat_cluster_bytes(const struct fat_fs *fs);

/* A short description of a result, such as "no such file or directory". */
const char *fat_result_name(enum fat_result result);

#endif /* AUREON_LIB_FAT_H */
