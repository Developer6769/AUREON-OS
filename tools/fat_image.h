/*
 * tools/fat_image.h - A disk image file as a struct fat_device, for the host
 * tools mkfs-aureon and fsck-aureon.
 */
#ifndef AUREON_TOOLS_FAT_IMAGE_H
#define AUREON_TOOLS_FAT_IMAGE_H

#include "lib/fs/fat.h"

#include <stdbool.h>
#include <stdio.h>

static bool image_read(void *context, uint64_t lba, uint32_t count, void *buffer)
{
    FILE *f = context;
    return fseek(f, (long)(lba * FAT_SECTOR_SIZE), SEEK_SET) == 0 &&
           fread(buffer, FAT_SECTOR_SIZE, count, f) == count;
}

static bool image_write(void *context, uint64_t lba, uint32_t count, const void *buffer)
{
    FILE *f = context;
    return fseek(f, (long)(lba * FAT_SECTOR_SIZE), SEEK_SET) == 0 &&
           fwrite(buffer, FAT_SECTOR_SIZE, count, f) == count && fflush(f) == 0;
}

/* Open `path` for reading and writing; false (with a message) if not. */
static bool open_image(const char *tool, const char *path, FILE **file, struct fat_device *device)
{
    *file = fopen(path, "r+b");
    if (*file == NULL || fseek(*file, 0, SEEK_END) != 0) {
        fprintf(stderr, "%s: cannot open %s\n", tool, path);
        return false;
    }
    const long size = ftell(*file);
    *device = (struct fat_device){*file, image_read, image_write,
                                  size > 0 ? (uint64_t)size / FAT_SECTOR_SIZE : 0,
                                  NULL}; /* closed when done: nothing to order */
    return true;
}

#endif /* AUREON_TOOLS_FAT_IMAGE_H */
