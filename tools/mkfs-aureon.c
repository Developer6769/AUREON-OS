/*
 * tools/mkfs-aureon.c - Format a disk image as FAT32 with AUREON's own FAT
 * code (lib/fs/fat.c), as `format disk` does in the OS.
 *
 *   mkfs-aureon image [label]
 *
 * The image must exist and be big enough (about 33 MiB or more): make one
 * with `truncate -s 64M disk.img`.
 */
#include "tools/fat_image.h"

#include <stdio.h>

int main(int argc, char **argv)
{
    if (argc < 2 || argc > 3) {
        fprintf(stderr, "usage: mkfs-aureon image [label]\n");
        return 2;
    }
    FILE *file;
    struct fat_device device;
    if (!open_image("mkfs-aureon", argv[1], &file, &device)) {
        return 2;
    }
    const char *label = argc == 3 ? argv[2] : "AUREON";
    enum fat_result r = fat_format(&device, label);
    struct fat_fs fs;
    if (r == FAT_OK) {
        r = fat_mount(&fs, &device);
    }
    if (r != FAT_OK) {
        fprintf(stderr, "mkfs-aureon: %s: %s\n", argv[1], fat_result_name(r));
        fclose(file);
        return 1;
    }
    uint32_t free_clusters = 0;
    fat_free_clusters(&fs, &free_clusters);
    printf("mkfs-aureon: %s: FAT32 \"%s\", %llu MiB, %u clusters of %u bytes free\n", argv[1],
           fs.label, (unsigned long long)(device.sectors * FAT_SECTOR_SIZE / 1024 / 1024),
           free_clusters, fat_cluster_bytes(&fs));
    fclose(file);
    return 0;
}
