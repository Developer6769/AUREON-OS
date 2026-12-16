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

int main(void)
{
    disk = calloc(DISK_SECTORS, FAT_SECTOR_SIZE);
    const char *input = getenv("FAT_INPUT");
    if (input != NULL) {
        test_input_image(input);
    } else {
        test_format_and_files();
        test_full_and_errors();
    }
    free(disk);
    UNIT_TEST_MAIN_END("fat");
}
