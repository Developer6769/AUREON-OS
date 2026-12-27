/*
 * tools/fsck-aureon.c - Check a FAT12, FAT16 or FAT32 disk image with
 * AUREON's own FAT code (lib/fs/fat.c), as `checkfs` does in the OS.
 *
 *   fsck-aureon [-f] image
 *
 * -f frees lost clusters. Exits 0 if the filesystem is clean, 1 if
 * problems were found, 2 if it could not be checked.
 */
#include "tools/fat_image.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void report(void *context, const char *problem, const char *name)
{
    (void)context;
    if (name[0] != '\0') {
        printf("  %s: %s\n", name, problem);
    } else {
        printf("  %s\n", problem);
    }
}

int main(int argc, char **argv)
{
    const bool fix = argc == 3 && strcmp(argv[1], "-f") == 0;
    if (argc != 2 && !fix) {
        fprintf(stderr, "usage: fsck-aureon [-f] image\n");
        return 2;
    }
    const char *path = argv[argc - 1];
    FILE *file;
    struct fat_device device;
    if (!open_image("fsck-aureon", path, &file, &device)) {
        return 2;
    }
    struct fat_fs fs;
    enum fat_result r = fat_mount(&fs, &device);
    if (r != FAT_OK) {
        fprintf(stderr, "fsck-aureon: %s: %s\n", path, fat_result_name(r));
        fclose(file);
        return 2;
    }
    void *memory = malloc(fat_check_memory(&fs));
    struct fat_check c;
    r = memory == NULL ? FAT_IO_ERROR : fat_check(&fs, memory, fix, &c, report, NULL);
    free(memory);
    fclose(file);
    if (r != FAT_OK) {
        fprintf(stderr, "fsck-aureon: %s: %s\n", path, fat_result_name(r));
        return 2;
    }
    printf("fsck-aureon: %s: FAT%u \"%s\": %u files, %u directories, %u clusters in use\n", path,
           fs.type, fs.label, c.files, c.directories, c.used_clusters);
    const uint32_t problems = c.lost_clusters + c.cross_links + c.bad_chains + c.size_mismatches;
    if (problems == 0 && !c.incomplete) {
        printf("fsck-aureon: clean\n");
        return 0;
    }
    printf("fsck-aureon: %u lost clusters%s, %u cross-linked, %u broken chains, "
           "%u files of the wrong size%s\n",
           c.lost_clusters, fix && c.lost_clusters != 0 ? " (freed)" : "", c.cross_links,
           c.bad_chains, c.size_mismatches,
           c.incomplete ? "; not every directory could be read" : "");
    return 1;
}
