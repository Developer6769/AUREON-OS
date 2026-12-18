/*
 * tests/unit/test_fat.c - Host tests for lib/fat.c, on a 64 MiB disk image
 * in memory.
 *
 * With FAT_IMAGE set in the environment, the finished image is written to
 * that file, for tools/fat-interop.sh to check with mtools. With FAT_INPUT
 * set, the image in that file (made by mtools) is mounted and read.
 */
#include "lib/fat.h"

#include "unit_test.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DISK_SECTORS (64u * 1024u * 1024u / FAT_SECTOR_SIZE)

static uint8_t *disk;
static uint64_t disk_sectors = DISK_SECTORS;
static bool fail_writes;

static bool disk_read(void *context, uint64_t lba, uint32_t count, void *buffer)
{
    (void)context;
    if (lba + count > disk_sectors) {
        return false;
    }
    memcpy(buffer, disk + lba * FAT_SECTOR_SIZE, (size_t)count * FAT_SECTOR_SIZE);
    return true;
}

static bool disk_write(void *context, uint64_t lba, uint32_t count, const void *buffer)
{
    (void)context;
    if (fail_writes || lba + count > disk_sectors) {
        return false;
    }
    memcpy(disk + lba * FAT_SECTOR_SIZE, buffer, (size_t)count * FAT_SECTOR_SIZE);
    return true;
}

static struct fat_device device(void)
{
    return (struct fat_device){NULL, disk_read, disk_write, disk_sectors};
}

/* Collects a listing as "name/" or "name:size" lines. */
struct listing {
    char text[16384];
    int count;
};

static void collect(void *context, const char *name, bool directory, uint32_t size)
{
    struct listing *l = context;
    char line[300];
    if (directory) {
        snprintf(line, sizeof line, "%s/\n", name);
    } else {
        snprintf(line, sizeof line, "%s:%u\n", name, size);
    }
    strncat(l->text, line, sizeof l->text - strlen(l->text) - 1);
    l->count++;
}

static struct listing list(struct fat_fs *fs, const char *path)
{
    struct listing l = {{0}, 0};
    CHECK_EQ(fat_list(fs, path, collect, &l), FAT_OK);
    return l;
}

static bool contains(const struct listing *l, const char *line)
{
    char wanted[300];
    snprintf(wanted, sizeof wanted, "%s\n", line);
    const bool found = strstr(l->text, wanted) != NULL;
    if (!found) {
        fprintf(stderr, "    listing lacks \"%s\":\n%s", line, l->text);
    }
    return found;
}

static bool file_is(struct fat_fs *fs, const char *path, const void *expected, uint32_t size)
{
    static uint8_t buffer[200000];
    uint32_t done = 0;
    const enum fat_result r = fat_read(fs, path, 0, buffer, sizeof buffer, &done);
    const bool same = r == FAT_OK && done == size && memcmp(buffer, expected, size) == 0;
    if (!same) {
        fprintf(stderr, "    %s: result %d, %u bytes, expected %u\n", path, r, done, size);
    }
    return same;
}

static void fill_pattern(uint8_t *buffer, size_t size, unsigned int seed)
{
    for (size_t i = 0; i < size; i++) {
        buffer[i] = (uint8_t)(i * 7 + seed + i / 251);
    }
}

static void test_format_and_files(void)
{
    struct fat_fs fs;
    struct fat_device d = device();
    d.sectors = 30u * 1024u * 1024u / FAT_SECTOR_SIZE;
    CHECK_EQ(fat_format(&d, "small"), FAT_TOO_SMALL);
    memset(disk, 0xaa, 1024);
    d = device();
    CHECK_EQ(fat_mount(&fs, &d), FAT_NOT_FAT);
    CHECK_EQ(fat_format(&d, "aureon"), FAT_OK);
    CHECK_EQ(fat_mount(&fs, &d), FAT_OK);
    CHECK_EQ(strcmp(fs.label, "AUREON"), 0);
    CHECK_EQ(fat_cluster_bytes(&fs), 512);
    uint32_t free_at_start;
    CHECK_EQ(fat_free_clusters(&fs, &free_at_start), FAT_OK);
    CHECK_EQ(free_at_start, fs.cluster_count - 1); /* the root takes one */
    CHECK_EQ(list(&fs, "").count, 0);

    /* A short name, a long one, and case-insensitive lookup. */
    CHECK_EQ(fat_write(&fs, "HELLO.TXT", "Hello", 5, false), FAT_OK);
    const char *long_name = "A long file name, with spaces.text";
    CHECK_EQ(fat_write(&fs, long_name, "long", 4, false), FAT_OK);
    struct listing l = list(&fs, "/");
    CHECK_EQ(l.count, 2);
    CHECK_EQ(contains(&l, "HELLO.TXT:5"), true);
    CHECK_EQ(contains(&l, "A long file name, with spaces.text:4"), true);
    CHECK_EQ(file_is(&fs, "hello.txt", "Hello", 5), true);
    CHECK_EQ(file_is(&fs, "a LONG file name, WITH spaces.TEXT", "long", 4), true);
    struct fat_stat st;
    CHECK_EQ(fat_stat(&fs, "Hello.txt", &st), FAT_OK);
    CHECK_EQ(st.directory, false);
    CHECK_EQ(st.size, 5);
    CHECK_EQ(fat_stat(&fs, "/", &st), FAT_OK);
    CHECK_EQ(st.directory, true);

    /* Two long names with the same start get different short names. */
    CHECK_EQ(fat_write(&fs, "Long Name One.txt", "1", 1, false), FAT_OK);
    CHECK_EQ(fat_write(&fs, "Long Name Two.txt", "22", 2, false), FAT_OK);
    CHECK_EQ(file_is(&fs, "long name one.txt", "1", 1), true);
    CHECK_EQ(file_is(&fs, "long name two.txt", "22", 2), true);

    /* Directories, and a file over many clusters. */
    CHECK_EQ(fat_mkdir(&fs, "docs"), FAT_OK);
    CHECK_EQ(fat_mkdir(&fs, "docs/notes"), FAT_OK);
    CHECK_EQ(fat_mkdir(&fs, "Docs"), FAT_EXISTS);
    CHECK_EQ(fat_mkdir(&fs, "missing/x"), FAT_NOT_FOUND);
    static uint8_t big[150000];
    fill_pattern(big, sizeof big, 3);
    CHECK_EQ(fat_write(&fs, "docs/notes/big.bin", big, 5000, false), FAT_OK);
    CHECK_EQ(file_is(&fs, "docs/notes/big.bin", big, 5000), true);
    CHECK_EQ(fat_write(&fs, "docs/notes/big.bin", big + 5000, 145000, true), FAT_OK);
    CHECK_EQ(file_is(&fs, "/docs/notes/big.bin", big, sizeof big), true);
    uint8_t part[3000];
    uint32_t done;
    CHECK_EQ(fat_read(&fs, "docs/notes/big.bin", 1001, part, sizeof part, &done), FAT_OK);
    CHECK_EQ(done, sizeof part);
    CHECK_EQ(memcmp(part, big + 1001, sizeof part), 0);
    CHECK_EQ(fat_read(&fs, "docs/notes/big.bin", 149990, part, sizeof part, &done), FAT_OK);
    CHECK_EQ(done, 10);
    CHECK_EQ(fat_read(&fs, "docs/notes/big.bin", 200000, part, sizeof part, &done), FAT_OK);
    CHECK_EQ(done, 0);
    /* Appending in small pieces, across sector and cluster ends. */
    CHECK_EQ(fat_write(&fs, "docs/log", NULL, 0, false), FAT_OK);
    for (int i = 0; i < 100; i++) {
        CHECK_EQ(fat_write(&fs, "docs/log", big + i * 37, 37, true), FAT_OK);
    }
    CHECK_EQ(file_is(&fs, "docs/log", big, 3700), true);

    /* Paths with "." and "..". */
    CHECK_EQ(fat_stat(&fs, "docs/notes/../notes/./big.bin", &st), FAT_OK);
    CHECK_EQ(st.size, sizeof big);
    CHECK_EQ(fat_write(&fs, "docs/notes/../../top.txt", "top", 3, false), FAT_OK);
    CHECK_EQ(file_is(&fs, "top.txt", "top", 3), true);
    CHECK_EQ(fat_stat(&fs, "../../hello.txt", &st), FAT_OK);
    CHECK_EQ(fat_remove(&fs, "docs/.."), FAT_BAD_NAME);

    /* Errors. */
    CHECK_EQ(fat_read(&fs, "nope", 0, part, 1, &done), FAT_NOT_FOUND);
    CHECK_EQ(fat_read(&fs, "docs", 0, part, 1, &done), FAT_IS_DIRECTORY);
    CHECK_EQ(fat_write(&fs, "docs", "x", 1, false), FAT_IS_DIRECTORY);
    CHECK_EQ(fat_stat(&fs, "hello.txt/x", &st), FAT_NOT_DIRECTORY);
    CHECK_EQ(fat_list(&fs, "hello.txt", collect, &l), FAT_NOT_DIRECTORY);
    CHECK_EQ(fat_write(&fs, "a:b", "x", 1, false), FAT_BAD_NAME);
    CHECK_EQ(fat_write(&fs, "trailing.", "x", 1, false), FAT_BAD_NAME);
    CHECK_EQ(fat_mkdir(&fs, "docs/x:y"), FAT_BAD_NAME);
    char name[300];
    memset(name, 'n', 256);
    name[256] = '\0';
    CHECK_EQ(fat_write(&fs, name, "x", 1, false), FAT_BAD_NAME);
    name[255] = '\0';
    CHECK_EQ(fat_write(&fs, name, "x", 1, false), FAT_OK);
    CHECK_EQ(file_is(&fs, name, "x", 1), true);

    /* A directory that grows past its first cluster (16 entries). */
    for (int i = 0; i < 40; i++) {
        char file[64];
        snprintf(file, sizeof file, "docs/notes/file number %d.txt", i);
        CHECK_EQ(fat_write(&fs, file, file, (uint32_t)strlen(file), false), FAT_OK);
    }
    CHECK_EQ(list(&fs, "docs/notes").count, 41);
    for (int i = 0; i < 40; i += 2) {
        char file[64];
        snprintf(file, sizeof file, "docs/notes/file number %d.txt", i);
        CHECK_EQ(fat_remove(&fs, file), FAT_OK);
    }
    CHECK_EQ(list(&fs, "docs/notes").count, 21);
    CHECK_EQ(file_is(&fs, "docs/notes/file number 39.txt", "docs/notes/file number 39.txt", 29),
             true);

    /* Removing. */
    CHECK_EQ(fat_remove(&fs, "docs"), FAT_NOT_EMPTY);
    CHECK_EQ(fat_remove(&fs, "/"), FAT_BAD_NAME);
    CHECK_EQ(fat_remove(&fs, "Long Name One.txt"), FAT_OK);
    CHECK_EQ(fat_stat(&fs, "long name one.txt", &st), FAT_NOT_FOUND);
    CHECK_EQ(file_is(&fs, "long name two.txt", "22", 2), true);

    /* Replacing a file with a shorter one frees its clusters. */
    uint32_t free_before, free_after;
    CHECK_EQ(fat_free_clusters(&fs, &free_before), FAT_OK);
    CHECK_EQ(fat_write(&fs, "docs/notes/big.bin", "tiny", 4, false), FAT_OK);
    CHECK_EQ(fat_free_clusters(&fs, &free_after), FAT_OK);
    CHECK_EQ(free_after, free_before + (sizeof big + 511) / 512 - 1);

    /* Everything is still there after mounting again. */
    struct fat_fs again;
    CHECK_EQ(fat_mount(&again, &d), FAT_OK);
    CHECK_EQ(file_is(&again, "docs/notes/big.bin", "tiny", 4), true);
    CHECK_EQ(file_is(&again, long_name, "long", 4), true);
    l = list(&again, "");
    CHECK_EQ(contains(&l, "docs/"), true);
    CHECK_EQ(contains(&l, "top.txt:3"), true);

    /* Write the image for the mtools check, if asked. */
    const char *image = getenv("FAT_IMAGE");
    if (image != NULL) {
        FILE *out = fopen(image, "wb");
        CHECK_EQ(out != NULL, true);
        if (out != NULL) {
            CHECK_EQ(fwrite(disk, FAT_SECTOR_SIZE, DISK_SECTORS, out), DISK_SECTORS);
            fclose(out);
        }
    }

    /* Removing everything gives back every cluster. */
    for (int i = 1; i < 40; i += 2) {
        char file[64];
        snprintf(file, sizeof file, "docs/notes/file number %d.txt", i);
        CHECK_EQ(fat_remove(&again, file), FAT_OK);
    }
    static const char *const all[] = {
        "docs/notes/big.bin", "docs/notes",       "docs/log", "docs", "top.txt",
        "hello.txt",          "long name two.txt"};
    for (size_t i = 0; i < sizeof all / sizeof all[0]; i++) {
        CHECK_EQ(fat_remove(&again, all[i]), FAT_OK);
    }
    CHECK_EQ(fat_remove(&again, long_name), FAT_OK);
    CHECK_EQ(fat_remove(&again, name), FAT_OK);
    CHECK_EQ(list(&again, "").count, 0);
    uint32_t free_at_end;
    CHECK_EQ(fat_free_clusters(&again, &free_at_end), FAT_OK);
    /* The root grew for the long names, and keeps its clusters. */
    CHECK_EQ(free_at_end <= free_at_start && free_at_end + 4 >= free_at_start, true);
}

static void test_full_and_errors(void)
{
    struct fat_fs fs;
    struct fat_device d = device();
    CHECK_EQ(fat_format(&d, NULL), FAT_OK);
    CHECK_EQ(fat_mount(&fs, &d), FAT_OK);
    CHECK_EQ(fs.label[0], '\0');
    /* Pretend the disk has only 100 clusters past the root. */
    fs.cluster_count = 101;
    static uint8_t data[60000];
    fill_pattern(data, sizeof data, 9);
    CHECK_EQ(fat_write(&fs, "fill", data, sizeof data, false), FAT_FULL);
    struct fat_stat st;
    CHECK_EQ(fat_stat(&fs, "fill", &st), FAT_OK);
    CHECK_EQ(st.size, 100 * 512); /* every cluster but the root's */
    CHECK_EQ(file_is(&fs, "fill", data, st.size), true);
    CHECK_EQ(fat_mkdir(&fs, "more"), FAT_FULL);
    CHECK_EQ(fat_remove(&fs, "fill"), FAT_OK);
    CHECK_EQ(fat_write(&fs, "fill", data, 1000, false), FAT_OK);

    fail_writes = true;
    CHECK_EQ(fat_write(&fs, "other", "x", 1, false), FAT_IO_ERROR);
    fail_writes = false;
    CHECK_EQ(strcmp(fat_result_name(FAT_NOT_FOUND), "no such file or directory"), 0);
}

/* Read an image made by mtools (see tools/fat-interop.sh). */
static void test_input_image(const char *path)
{
    FILE *in = fopen(path, "rb");
    CHECK_EQ(in != NULL, true);
    if (in == NULL) {
        return;
    }
    memset(disk, 0, (size_t)DISK_SECTORS * FAT_SECTOR_SIZE);
    const size_t sectors = fread(disk, FAT_SECTOR_SIZE, DISK_SECTORS, in);
    fclose(in);
    disk_sectors = sectors;
    struct fat_fs fs;
    struct fat_device d = device();
    CHECK_EQ(fat_mount(&fs, &d), FAT_OK);
    const char text[] = "Written by mtools.\n";
    CHECK_EQ(file_is(&fs, "From mtools/Long Name Made Elsewhere.txt", text, sizeof text - 1), true);
    CHECK_EQ(fat_write(&fs, "From mtools/reply.txt", "AUREON was here\n", 16, false), FAT_OK);
    FILE *out = fopen(path, "wb");
    CHECK_EQ(out != NULL, true);
    if (out != NULL) {
        fwrite(disk, FAT_SECTOR_SIZE, sectors, out);
        fclose(out);
    }
    disk_sectors = DISK_SECTORS;
}

/*
 * A FAT12 or FAT16 volume as other systems make them: a 1.44 MB floppy
 * (FAT12: 224 root entries, 1-sector clusters) or 32 MiB (FAT16: 512 root
 * entries, 4-sector clusters).
 */
static void make_small_fat(int type)
{
    const uint32_t sectors = type == 12 ? 2880 : 65536;
    const uint32_t spc = type == 12 ? 1 : 4;
    const uint32_t root_entries = type == 12 ? 224 : 512;
    const uint32_t fat_sectors = type == 12 ? 9 : 64;
    memset(disk, 0, (size_t)sectors * FAT_SECTOR_SIZE);
    disk_sectors = sectors;
    uint8_t *b = disk;
    b[0] = 0xeb;
    b[1] = 0x3c;
    b[2] = 0x90;
    memcpy(b + 3, "MSDOS5.0", 8);
    b[11] = 0x00; /* 512 bytes a sector */
    b[12] = 0x02;
    b[13] = (uint8_t)spc;
    b[14] = 1; /* reserved sectors */
    b[16] = 2; /* FATs */
    b[17] = (uint8_t)(root_entries & 0xff);
    b[18] = (uint8_t)(root_entries >> 8);
    b[19] = (uint8_t)(sectors & 0xff); /* 16-bit total: both fit */
    b[20] = (uint8_t)(sectors >> 8);
    if (sectors > 0xffff) {
        b[19] = b[20] = 0;
        b[32] = (uint8_t)sectors;
        b[33] = (uint8_t)(sectors >> 8);
        b[34] = (uint8_t)(sectors >> 16);
    }
    b[21] = 0xf8;
    b[22] = (uint8_t)fat_sectors;
    b[38] = 0x29;
    memcpy(b + 43, type == 12 ? "FLOPPY     " : "SMALLDISK  ", 11);
    memcpy(b + 54, type == 12 ? "FAT12   " : "FAT16   ", 8);
    b[510] = 0x55;
    b[511] = 0xaa;
    for (uint32_t copy = 0; copy < 2; copy++) {
        uint8_t *fat = disk + (1 + (size_t)copy * fat_sectors) * FAT_SECTOR_SIZE;
        if (type == 12) {
            fat[0] = 0xf8; /* entries 0 and 1: the media byte, then end */
            fat[1] = 0xff;
            fat[2] = 0xff;
        } else {
            fat[0] = 0xf8;
            fat[1] = fat[2] = fat[3] = 0xff;
        }
    }
}

static void test_small_fat(int type)
{
    make_small_fat(type);
    struct fat_fs fs;
    struct fat_device d = device();
    CHECK_EQ(fat_mount(&fs, &d), FAT_OK);
    CHECK_EQ(fs.type, (uint32_t)type);
    CHECK_EQ(strcmp(fs.label, type == 12 ? "FLOPPY" : "SMALLDISK"), 0);
    uint32_t free_before;
    CHECK_EQ(fat_free_clusters(&fs, &free_before), FAT_OK);
    CHECK_EQ(free_before, type == 12 ? 2847u : 16343u);

    /* Files in the fixed root, a directory, and a big file whose chain on
     * FAT12 runs past cluster 341, where entries straddle FAT sectors. */
    CHECK_EQ(fat_write(&fs, "hello.txt", "hi\n", 3, false), FAT_OK);
    CHECK_EQ(fat_mkdir(&fs, "Some Directory"), FAT_OK);
    static uint8_t big[300 * 1024];
    for (size_t i = 0; i < sizeof big; i++) {
        big[i] = (uint8_t)(i * 7 + i / 512);
    }
    CHECK_EQ(fat_write(&fs, "Some Directory/A long file name.bin", big, sizeof big, false), FAT_OK);
    CHECK_EQ(fat_write(&fs, "Some Directory/A long file name.bin", "tail", 4, true), FAT_OK);

    /* All of it again from a fresh mount. */
    CHECK_EQ(fat_mount(&fs, &d), FAT_OK);
    CHECK_EQ(file_is(&fs, "hello.txt", "hi\n", 3), true);
    struct fat_stat st;
    CHECK_EQ(fat_stat(&fs, "Some Directory/A long file name.bin", &st), FAT_OK);
    CHECK_EQ(st.size, (uint32_t)sizeof big + 4);
    static uint8_t back[300 * 1024 + 4];
    CHECK_EQ(fat_read(&fs, "Some Directory/A long file name.bin", 0, back, sizeof back, &st.size),
             FAT_OK);
    CHECK_EQ(memcmp(back, big, sizeof big), 0);
    CHECK_EQ(memcmp(back + sizeof big, "tail", 4), 0);
    CHECK_EQ(fat_stat(&fs, "Some Directory/..", &st), FAT_OK);
    CHECK_EQ(st.directory, true);
    CHECK_EQ(file_is(&fs, "Some Directory/../hello.txt", "hi\n", 3), true);

    /* The fixed root fills up: no growing it. */
    enum fat_result r = FAT_OK;
    uint32_t made = 0;
    for (; made < 1000 && r == FAT_OK; made++) {
        char name[16];
        snprintf(name, sizeof name, "F%u.TXT", made);
        r = fat_write(&fs, name, "x", 1, false);
    }
    CHECK_EQ(r, FAT_FULL);
    /* Every root entry used, less the few hello.txt and the directory take. */
    const uint32_t root_entries = type == 12 ? 224u : 512u;
    CHECK_EQ(made - 1 > root_entries - 8 && made - 1 < root_entries, true);

    /* Removing everything gives every cluster back. */
    for (uint32_t i = 0; i + 1 < made; i++) {
        char name[16];
        snprintf(name, sizeof name, "F%u.TXT", i);
        CHECK_EQ(fat_remove(&fs, name), FAT_OK);
    }
    CHECK_EQ(fat_remove(&fs, "Some Directory/A long file name.bin"), FAT_OK);
    CHECK_EQ(fat_remove(&fs, "Some Directory"), FAT_OK);
    CHECK_EQ(fat_remove(&fs, "hello.txt"), FAT_OK);
    uint32_t free_after;
    CHECK_EQ(fat_free_clusters(&fs, &free_after), FAT_OK);
    CHECK_EQ(free_after, free_before);
    disk_sectors = DISK_SECTORS;
}

/* Set a FAT32 entry in both FAT copies, straight on the disk. */
static void set_fat(const struct fat_fs *fs, uint32_t cluster, uint32_t value)
{
    for (uint32_t copy = 0; copy < fs->fat_count; copy++) {
        uint8_t *p =
            disk +
            ((size_t)fs->reserved_sectors + (size_t)copy * fs->fat_sectors) * FAT_SECTOR_SIZE +
            (size_t)cluster * 4;
        p[0] = (uint8_t)value;
        p[1] = (uint8_t)(value >> 8);
        p[2] = (uint8_t)(value >> 16);
        p[3] = (uint8_t)(value >> 24);
    }
}

static int problems;
static void count_problem(void *context, const char *problem, const char *name)
{
    (void)context;
    (void)problem;
    (void)name;
    problems++;
}

/* Check, after mounting the disk afresh. */
static struct fat_check check(struct fat_fs *fs, bool fix)
{
    struct fat_device d = device();
    CHECK_EQ(fat_mount(fs, &d), FAT_OK);
    void *memory = malloc(fat_check_memory(fs));
    struct fat_check report;
    problems = 0;
    CHECK_EQ(fat_check(fs, memory, fix, &report, count_problem, NULL), FAT_OK);
    free(memory);
    return report;
}

static void test_check(void)
{
    memset(disk, 0, (size_t)DISK_SECTORS * FAT_SECTOR_SIZE);
    struct fat_device d = device();
    CHECK_EQ(fat_format(&d, "CHECK"), FAT_OK);
    struct fat_fs fs;
    CHECK_EQ(fat_mount(&fs, &d), FAT_OK);
    /* Clusters in order: the root 2, a.txt 3, dir 4, b.bin from 5 on. */
    const uint32_t cluster_bytes = fat_cluster_bytes(&fs);
    static uint8_t b[8000];
    memset(b, 'b', sizeof b);
    CHECK_EQ(fat_write(&fs, "a.txt", "aaa", 3, false), FAT_OK);
    CHECK_EQ(fat_mkdir(&fs, "dir"), FAT_OK);
    CHECK_EQ(fat_write(&fs, "dir/b.bin", b, sizeof b, false), FAT_OK);
    CHECK_EQ(fat_mkdir(&fs, "dir/sub"), FAT_OK);
    CHECK_EQ(fat_write(&fs, "dir/sub/c.txt", "c", 1, false), FAT_OK);
    CHECK_EQ(fat_write(&fs, "empty", "", 0, false), FAT_OK);
    const uint32_t b_clusters = (uint32_t)((sizeof b + cluster_bytes - 1) / cluster_bytes);
    CHECK_EQ(b_clusters > 2, true);

    struct fat_check r = check(&fs, false);
    CHECK_EQ(r.files, 4u);
    CHECK_EQ(r.directories, 2u);
    CHECK_EQ(r.used_clusters, 1u + 1u + 1u + b_clusters + 1u + 1u);
    CHECK_EQ(r.lost_clusters + r.cross_links + r.bad_chains + r.size_mismatches, 0u);
    CHECK_EQ(problems, 0);

    /* A cluster marked used that no file has: lost; fixing frees it. */
    set_fat(&fs, fs.cluster_count, 0x0fffffffu);
    r = check(&fs, false);
    CHECK_EQ(r.lost_clusters, 1u);
    CHECK_EQ(problems, 1);
    r = check(&fs, true);
    CHECK_EQ(r.lost_clusters, 1u);
    r = check(&fs, false);
    CHECK_EQ(r.lost_clusters, 0u);

    /* b.bin's chain cut after its first cluster: its size no longer fits,
     * and the rest of its clusters are lost. */
    set_fat(&fs, 5, 0x0fffffffu);
    r = check(&fs, false);
    CHECK_EQ(r.size_mismatches, 1u);
    CHECK_EQ(r.lost_clusters, b_clusters - 1);
    set_fat(&fs, 5, 6); /* mended */
    r = check(&fs, false);
    CHECK_EQ(r.size_mismatches + r.lost_clusters, 0u);

    /* a.txt's chain run on into b.bin's: cross-linked. */
    set_fat(&fs, 3, 6);
    r = check(&fs, false);
    CHECK_EQ(r.cross_links, 1u);
    CHECK_EQ(r.size_mismatches, 1u); /* a.txt: 3 bytes, but several clusters */
    set_fat(&fs, 3, 0x0fffffffu);

    /* A chain into a free cluster, and one off the disk. */
    set_fat(&fs, 5, fs.cluster_count + 1); /* a free cluster, the last */
    r = check(&fs, false);
    CHECK_EQ(r.bad_chains, 1u);
    set_fat(&fs, 5, 0x0ffffff0u); /* past the last cluster */
    r = check(&fs, false);
    CHECK_EQ(r.bad_chains, 1u);
    set_fat(&fs, 5, 6);
    r = check(&fs, false);
    CHECK_EQ(r.bad_chains + r.cross_links + r.lost_clusters + r.size_mismatches, 0u);
}

/* Point a.txt's directory entry at `cluster`, straight on the disk. */
static void set_start_cluster(const struct fat_fs *fs, uint32_t cluster)
{
    uint8_t *root = disk + (size_t)fs->data_start * FAT_SECTOR_SIZE; /* cluster 2 */
    uint8_t *entry = NULL;
    for (size_t at = 0; at < fat_cluster_bytes(fs); at += 32) {
        /* Its short entry: "A" and ".TXT", whatever tail the long name
         * gave it, and not a long-name entry (attributes 0x0f). */
        if (root[at] == 'A' && memcmp(root + at + 8, "TXT", 3) == 0 && root[at + 11] != 0x0f) {
            entry = root + at;
        }
    }
    CHECK_EQ(entry != NULL, true);
    if (entry == NULL) {
        return;
    }
    entry[20] = (uint8_t)(cluster >> 16);
    entry[21] = (uint8_t)(cluster >> 24);
    entry[26] = (uint8_t)cluster;
    entry[27] = (uint8_t)(cluster >> 8);
}

/* A file whose entry names a cluster that cannot hold data (1 is
 * reserved; the others lie past the last cluster): appending must report
 * the disk as corrupt and write nothing at all, neither the data (which
 * would land outside the volume's clusters) nor a FAT entry for that
 * cluster (which would land outside the FAT). */
static void test_corrupt_start_cluster(void)
{
    memset(disk, 0, (size_t)DISK_SECTORS * FAT_SECTOR_SIZE);
    struct fat_device d = device();
    CHECK_EQ(fat_format(&d, "CORRUPT"), FAT_OK);
    struct fat_fs fs;
    CHECK_EQ(fat_mount(&fs, &d), FAT_OK);
    CHECK_EQ(fat_write(&fs, "a.txt", "aaa", 3, false), FAT_OK);
    const size_t disk_bytes = (size_t)DISK_SECTORS * FAT_SECTOR_SIZE;
    uint8_t *before = malloc(disk_bytes);
    const uint32_t bad[] = {1, fs.cluster_count + 2, 0x0ffffff0u};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        set_start_cluster(&fs, bad[i]);
        CHECK_EQ(fat_mount(&fs, &d), FAT_OK);
        memcpy(before, disk, disk_bytes);
        CHECK_EQ(fat_write(&fs, "a.txt", "xyz", 3, true), FAT_CORRUPT);
        CHECK_EQ(memcmp(before, disk, disk_bytes), 0);
        /* Replacing the file drops the bad chain and works. */
        CHECK_EQ(fat_write(&fs, "a.txt", "new", 3, false), FAT_OK);
        CHECK_EQ(file_is(&fs, "a.txt", "new", 3), true);
    }
    free(before);
}

int main(void)
{
    disk = calloc(DISK_SECTORS, FAT_SECTOR_SIZE);
    const char *input = getenv("FAT_INPUT");
    if (input != NULL) {
        test_input_image(input);
    } else {
        test_format_and_files();
        test_full_and_errors();
        test_small_fat(12);
        test_small_fat(16);
        test_check();
        test_corrupt_start_cluster();
    }
    free(disk);
    UNIT_TEST_MAIN_END("fat");
}
