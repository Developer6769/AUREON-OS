/*
 * tests/unit/test_fat.c - Host tests for lib/fs/fat.c, on a 64 MiB disk image
 * in memory.
 *
 * With FAT_IMAGE set in the environment, the finished image is written to
 * that file, for tools/fat-interop.sh to check with mtools. With FAT_INPUT
 * set, the image in that file (made by mtools) is mounted and read.
 */
#include "lib/fs/fat.h"

#include "unit_test.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DISK_SECTORS (64u * 1024u * 1024u / FAT_SECTOR_SIZE)

static uint8_t *disk;
static uint64_t disk_sectors = DISK_SECTORS;
static bool fail_writes;

/* For the crash tests: writes allowed before the disk "loses power"
 * (negative: no limit), a count of writes, and an undo log of the sectors
 * overwritten, so each trial can put the image back cheaply. */
static long writes_left = -1;
static size_t writes_done, reads_done;
struct undo {
    uint64_t lba;
    uint8_t data[FAT_SECTOR_SIZE];
};
static struct undo *undo_log;
static size_t undo_count, undo_capacity;
static size_t flushed_count; /* writes in the log the disk was told to keep */

static bool disk_read(void *context, uint64_t lba, uint32_t count, void *buffer)
{
    (void)context;
    if (lba + count > disk_sectors) {
        return false;
    }
    reads_done++;
    memcpy(buffer, disk + lba * FAT_SECTOR_SIZE, (size_t)count * FAT_SECTOR_SIZE);
    return true;
}

static bool disk_write(void *context, uint64_t lba, uint32_t count, const void *buffer)
{
    (void)context;
    if (fail_writes || lba + count > disk_sectors || writes_left == 0) {
        return false;
    }
    if (writes_left > 0) {
        writes_left--;
    }
    writes_done++;
    for (uint32_t i = 0; i < count; i++) {
        if (undo_count == undo_capacity) {
            undo_capacity = undo_capacity == 0 ? 256 : undo_capacity * 2;
            undo_log = realloc(undo_log, undo_capacity * sizeof *undo_log);
        }
        undo_log[undo_count].lba = lba + i;
        memcpy(undo_log[undo_count].data, disk + (lba + i) * FAT_SECTOR_SIZE, FAT_SECTOR_SIZE);
        undo_count++;
    }
    memcpy(disk + lba * FAT_SECTOR_SIZE, buffer, (size_t)count * FAT_SECTOR_SIZE);
    return true;
}

static bool disk_flush(void *context)
{
    (void)context;
    if (writes_left == 0) {
        return false; /* the power is gone */
    }
    flushed_count = undo_count;
    return true;
}

/* The power went while the disk still held writes in its own cache: of
 * each sector written since the last flush, only its first few writes (at
 * random, perhaps none) reached the medium, whatever the order between
 * sectors. The log stays whole, for undo_writes(). */
static void lose_disk_cache(void)
{
    static uint64_t kept[4096];
    size_t kept_count = 0;
    for (size_t i = undo_count; i > flushed_count; i--) {
        const struct undo *u = &undo_log[i - 1];
        bool keep = false;
        for (size_t k = 0; k < kept_count; k++) {
            keep |= kept[k] == u->lba;
        }
        if (!keep && (rand() & 1) != 0 && kept_count < sizeof kept / sizeof kept[0]) {
            kept[kept_count++] = u->lba;
            keep = true;
        }
        if (!keep) {
            memcpy(disk + u->lba * FAT_SECTOR_SIZE, u->data, FAT_SECTOR_SIZE);
        }
    }
}

/* Put back every sector written since the log was last emptied. */
static void undo_writes(void)
{
    while (undo_count > 0) {
        undo_count--;
        memcpy(disk + undo_log[undo_count].lba * FAT_SECTOR_SIZE, undo_log[undo_count].data,
               FAT_SECTOR_SIZE);
    }
    flushed_count = 0;
}

static struct fat_device device(void)
{
    return (struct fat_device){NULL, disk_read, disk_write, disk_sectors, disk_flush};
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

/* Every offset and length class against the data written: whole sectors
 * come straight from the disk, over neighbouring clusters, partial ones
 * through the cache. */
static void check_reads(struct fat_fs *fs, const char *path, const uint8_t *data, uint32_t size)
{
    static uint8_t got[70000];
    static const uint32_t offsets[] = {0, 1, 511, 512, 513, 1024, 4095, 4096, 30000};
    static const uint32_t lengths[] = {1, 511, 512, 513, 1536, 4096, 9000, 70000};
    size_t bad = 0;
    for (size_t i = 0; i < sizeof offsets / sizeof offsets[0]; i++) {
        for (size_t j = 0; j < sizeof lengths / sizeof lengths[0]; j++) {
            const uint32_t at = offsets[i], want = lengths[j];
            const uint32_t expect = at >= size ? 0 : want < size - at ? want : size - at;
            uint32_t done = 0;
            memset(got, 0, sizeof got);
            bad += fat_read(fs, path, at, got, want, &done) != FAT_OK || done != expect ||
                   memcmp(got, data + (at < size ? at : 0), expect) != 0;
        }
    }
    CHECK_EQ(bad, 0);
}

/* Reads of a contiguous file take few requests; a file whose clusters are
 * scattered, and one with a change still in the cache, read right. */
static void test_read_runs(void)
{
    struct fat_fs fs;
    struct fat_device d = device();
    CHECK_EQ(fat_format(&d, NULL), FAT_OK);
    CHECK_EQ(fat_mount(&fs, &d), FAT_OK);
    static uint8_t data[64000], other[64000];
    fill_pattern(data, sizeof data, 5);
    fill_pattern(other, sizeof other, 6);

    CHECK_EQ(fat_write(&fs, "contiguous", data, sizeof data, false), FAT_OK);
    reads_done = 0;
    uint32_t done = 0;
    static uint8_t got[64000];
    CHECK_EQ(fat_read(&fs, "contiguous", 0, got, sizeof got, &done), FAT_OK);
    CHECK_EQ(done, sizeof data);
    CHECK_EQ(memcmp(got, data, sizeof data), 0);
    CHECK_EQ(reads_done < 10, true); /* 125 sectors: one request, and the FAT */
    check_reads(&fs, "contiguous", data, sizeof data);

    /* Two files grown in turns: their clusters alternate. */
    for (uint32_t at = 0; at < sizeof data; at += 1000) {
        CHECK_EQ(fat_write(&fs, "a", data + at, 1000, at > 0), FAT_OK);
        CHECK_EQ(fat_write(&fs, "b", other + at, 1000, at > 0), FAT_OK);
    }
    check_reads(&fs, "a", data, sizeof data);
    check_reads(&fs, "b", other, sizeof other);

    /* A sector changed in the cache, not yet on the disk: a partial read
     * caches the file's first sector, which is then changed there. A
     * whole-sector read past the cache must see the change. */
    uint8_t byte;
    CHECK_EQ(fat_read(&fs, "contiguous", 1, &byte, 1, &done), FAT_OK);
    struct fat_cached_sector *cached = NULL;
    for (int i = 0; i < FAT_CACHE_SECTORS; i++) {
        if (fs.cached[i].valid && fs.cached[i].data[1] == data[1] &&
            memcmp(fs.cached[i].data, data, FAT_SECTOR_SIZE) == 0) {
            cached = &fs.cached[i];
        }
    }
    CHECK_EQ(cached != NULL, true);
    if (cached != NULL) {
        cached->data[1] = (uint8_t)~data[1];
        cached->dirty = true;
        CHECK_EQ(fat_read(&fs, "contiguous", 0, got, 1024, &done), FAT_OK);
        CHECK_EQ(got[1], (uint8_t)~data[1]);
        CHECK_EQ(cached->dirty, false);
        CHECK_EQ(disk[cached->lba * FAT_SECTOR_SIZE + 1], (uint8_t)~data[1]);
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

/* More directories than the check can follow: the files in those it never
 * read are not lost, and fixing must not free their clusters. */
static void test_check_incomplete(void)
{
    memset(disk, 0, (size_t)DISK_SECTORS * FAT_SECTOR_SIZE);
    struct fat_device d = device();
    CHECK_EQ(fat_format(&d, "MANY"), FAT_OK);
    struct fat_fs fs;
    CHECK_EQ(fat_mount(&fs, &d), FAT_OK);
    char name[16];
    for (int i = 0; i < 1100; i++) {
        snprintf(name, sizeof name, "D%d", i);
        CHECK_EQ(fat_mkdir(&fs, name), FAT_OK);
        snprintf(name, sizeof name, "D%d/F", i);
        CHECK_EQ(fat_write(&fs, name, "x", 1, false), FAT_OK);
    }
    uint32_t free_before, free_after;
    CHECK_EQ(fat_free_clusters(&fs, &free_before), FAT_OK);
    CHECK_EQ(check(&fs, true).incomplete, true);
    CHECK_EQ(fat_free_clusters(&fs, &free_after), FAT_OK);
    CHECK_EQ(free_after, free_before);

    /* The same for a directory whose own chain is broken. */
    CHECK_EQ(fat_format(&d, "BROKEN"), FAT_OK);
    CHECK_EQ(fat_mount(&fs, &d), FAT_OK);
    CHECK_EQ(fat_mkdir(&fs, "D"), FAT_OK); /* cluster 3 */
    CHECK_EQ(fat_write(&fs, "D/F", "x", 1, false), FAT_OK);
    set_fat(&fs, 3, 0x0ffffff0u); /* past the last cluster */
    CHECK_EQ(fat_mount(&fs, &d), FAT_OK);
    CHECK_EQ(fat_free_clusters(&fs, &free_before), FAT_OK);
    CHECK_EQ(check(&fs, true).incomplete, true);
    CHECK_EQ(fat_free_clusters(&fs, &free_after), FAT_OK);
    CHECK_EQ(free_after, free_before);
}

/* A full directory whose chain leads back to itself: every walk must end. */
static void test_directory_loop(void)
{
    memset(disk, 0, (size_t)DISK_SECTORS * FAT_SECTOR_SIZE);
    struct fat_device d = device();
    CHECK_EQ(fat_format(&d, NULL), FAT_OK);
    struct fat_fs fs;
    CHECK_EQ(fat_mount(&fs, &d), FAT_OK);
    for (uint32_t i = 0; i < fat_cluster_bytes(&fs) / 32; i++) {
        char name[16];
        snprintf(name, sizeof name, "F%u", i);
        CHECK_EQ(fat_write(&fs, name, "", 0, false), FAT_OK);
    }
    set_fat(&fs, fs.root_cluster, fs.root_cluster);
    CHECK_EQ(fat_mount(&fs, &d), FAT_OK);
    struct fat_stat st;
    CHECK_EQ(fat_stat(&fs, "F1", &st), FAT_OK);
    CHECK_EQ(fat_stat(&fs, "NONE", &st), FAT_CORRUPT);
    CHECK_EQ(fat_write(&fs, "NONE", "x", 1, false), FAT_CORRUPT);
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

/* Random writes at offsets against a copy in memory, gaps included, beside a
 * second file whose clusters lie between; then on a full disk, where what the
 * file held must stay. */
static void test_write_at(int type)
{
    if (type == 32) {
        memset(disk, 0, (size_t)DISK_SECTORS * FAT_SECTOR_SIZE);
        struct fat_device d = device();
        CHECK_EQ(fat_format(&d, "WRITEAT"), FAT_OK);
    } else {
        make_small_fat(type);
    }
    struct fat_device d = device();
    struct fat_fs fs;
    CHECK_EQ(fat_mount(&fs, &d), FAT_OK);
    enum { MODEL = 60000 };
    static uint8_t model[MODEL], data[9000];
    memset(model, 0, sizeof model);
    uint32_t size = 0;
    CHECK_EQ(fat_write_at(&fs, "f", 0, "x", 1), FAT_NOT_FOUND);
    CHECK_EQ(fat_write(&fs, "f", "", 0, false), FAT_OK);
    for (int round = 0; round < 300; round++) {
        /* Mostly near the end so far, at times on a sector's or a cluster's
         * bounds. */
        uint32_t offset = (uint32_t)rand() % (size + 3000);
        uint32_t n = (uint32_t)rand() % (round % 4 == 0 ? sizeof data : 700);
        if (round % 5 == 0) {
            offset &= ~511u;
            n &= ~511u;
        }
        offset = offset < MODEL ? offset : MODEL;
        n = n < MODEL - offset ? n : MODEL - offset;
        fill_pattern(data, n, (unsigned int)round);
        CHECK_EQ(fat_write_at(&fs, "f", offset, data, n), FAT_OK);
        memcpy(model + offset, data, n);
        size = offset + n > size ? offset + n : size;
        if (round % 10 == 0) {
            CHECK_EQ(fat_write(&fs, "between", data, n < 600 ? n : 600, true), FAT_OK);
            CHECK_EQ(fat_mount(&fs, &d), FAT_OK);
            CHECK_EQ(file_is(&fs, "f", model, size), true);
        }
    }
    CHECK_EQ(file_is(&fs, "f", model, size), true);
    struct fat_check report;
    void *memory = malloc(fat_check_memory(&fs));
    CHECK_EQ(fat_check(&fs, memory, false, &report, NULL, NULL), FAT_OK);
    CHECK_EQ(report.lost_clusters + report.cross_links + report.bad_chains, 0);
    CHECK_EQ(report.size_mismatches, 0);
    free(memory);
    /* One byte in place costs a few sectors, not the whole file. */
    writes_done = 0;
    CHECK_EQ(fat_write_at(&fs, "f", 100, "y", 1), FAT_OK);
    model[100] = 'y';
    CHECK_EQ(writes_done < 10, true);
    if (type == 12) {
        CHECK_EQ(fat_write_at(&fs, "f", 2000, model, 1), FAT_OK);
        model[2000] = model[0];
        CHECK_EQ(fat_write_at(&fs, "f", 2880 * 512 + 10, "z", 1), FAT_FULL);
        static uint8_t now[MODEL];
        uint32_t got;
        CHECK_EQ(fat_read(&fs, "f", 0, now, size, &got), FAT_OK);
        CHECK_EQ(got == size && memcmp(now, model, size) == 0, true);
    }
    disk_sectors = DISK_SECTORS;
}

/* The clusters of a tree: with everything below the root in it, what
 * fat_check() counts; on a looped directory, an end. */
static void test_tree(void)
{
    memset(disk, 0, (size_t)DISK_SECTORS * FAT_SECTOR_SIZE);
    struct fat_device d = device();
    CHECK_EQ(fat_format(&d, "TREE"), FAT_OK);
    struct fat_fs fs;
    CHECK_EQ(fat_mount(&fs, &d), FAT_OK);
    static uint32_t queue[FAT_TREE_QUEUE];
    static uint8_t data[20000];
    uint32_t clusters;
    CHECK_EQ(fat_mkdir(&fs, "a"), FAT_OK);
    CHECK_EQ(fat_tree_clusters(&fs, "a", queue, &clusters), FAT_OK);
    CHECK_EQ(clusters, 1);
    CHECK_EQ(fat_mkdir(&fs, "a/b"), FAT_OK);
    CHECK_EQ(fat_write(&fs, "a/b/deep", data, sizeof data, false), FAT_OK);
    CHECK_EQ(fat_write(&fs, "a/one", data, 1, false), FAT_OK);
    CHECK_EQ(fat_write(&fs, "a/none", data, 0, false), FAT_OK);
    for (int i = 0; i < 60; i++) { /* more than a cluster of entries */
        char name[24];
        snprintf(name, sizeof name, "a/b/sub-%d", i);
        CHECK_EQ(fat_mkdir(&fs, name), FAT_OK);
    }
    CHECK_EQ(fat_tree_clusters(&fs, "a", queue, &clusters), FAT_OK);
    void *memory = malloc(fat_check_memory(&fs));
    struct fat_check report;
    CHECK_EQ(fat_check(&fs, memory, false, &report, NULL, NULL), FAT_OK);
    free(memory);
    CHECK_EQ(clusters, report.used_clusters - 1); /* all but the root's */
    CHECK_EQ(fat_tree_clusters(&fs, "a/one", queue, &clusters), FAT_NOT_DIRECTORY);
    CHECK_EQ(fat_tree_clusters(&fs, "nobody", queue, &clusters), FAT_NOT_FOUND);
    set_fat(&fs, fs.root_cluster, fs.root_cluster);
    CHECK_EQ(fat_mount(&fs, &d), FAT_OK);
    CHECK_EQ(fat_tree_clusters(&fs, "/", queue, &clusters) != FAT_OK, true);
}

/* ---- Crash safety --------------------------------------------------------
 *
 * Each operation is run again and again on the same image, with the disk
 * failing every write from the Nth on, for each N up to the number the
 * operation makes: a loss of power at every point. After each, a fresh
 * mount must find a sound volume (no cross-links, no chains into free
 * clusters), the files the operation did not touch unchanged, and the one
 * it did touch either as it was or as it was meant to be. Lost clusters
 * are allowed: checkfs reclaims them.
 */

static uint8_t old_data[1300], new_data[1700], appended[900];
#define WRITE_AT 600u
static int filler_files; /* d/f0.txt ... made by crash_setup() */

enum crash_op {
    OP_APPEND,
    OP_WRITE_AT, /* over the end of old.bin, and past it */
    OP_REWRITE,
    OP_REWRITE_BELOW, /* a file whose data lies below its directory */
    OP_CREATE,
    OP_MKDIR,
    OP_REMOVE,
    OP_GROW_DIRECTORY
};
static const char *const crash_op_names[] = {
    "append", "write at an offset", "rewrite", "rewrite below its directory", "create", "mkdir",
    "remove", "grow a directory"};

static enum fat_result run_op(struct fat_fs *fs, enum crash_op op)
{
    switch (op) {
    case OP_APPEND:
        return fat_write(fs, "old.bin", appended, sizeof appended, true);
    case OP_WRITE_AT:
        return fat_write_at(fs, "old.bin", WRITE_AT, appended, sizeof appended);
    case OP_REWRITE:
        return fat_write(fs, "old.bin", new_data, sizeof new_data, false);
    case OP_REWRITE_BELOW:
        return fat_write(fs, "hi/f.bin", new_data, sizeof new_data, false);
    case OP_CREATE:
        return fat_write(fs, "new.bin", new_data, sizeof new_data, false);
    case OP_MKDIR:
        return fat_mkdir(fs, "made");
    case OP_REMOVE:
        return fat_remove(fs, "old.bin");
    case OP_GROW_DIRECTORY:
        return fat_write(fs, "d/grow.bin", new_data, sizeof new_data, false);
    }
    return FAT_IO_ERROR;
}

/* Whether `path` holds exactly `size` bytes of `data`, or is absent when
 * `data` is NULL. */
static bool holds(struct fat_fs *fs, const char *path, const void *data, uint32_t size)
{
    struct fat_stat st;
    const enum fat_result r = fat_stat(fs, path, &st);
    if (data == NULL) {
        return r == FAT_NOT_FOUND;
    }
    return r == FAT_OK && file_is(fs, path, data, size);
}

/* old.bin after a write at an offset, cut short or not: each byte it had is
 * the old or the new one, and each past them the new one. */
static bool written_at(struct fat_fs *fs)
{
    static uint8_t now[WRITE_AT + sizeof appended];
    uint32_t got;
    if (fat_read(fs, "old.bin", 0, now, sizeof now, &got) != FAT_OK || got < sizeof old_data) {
        return false;
    }
    for (uint32_t i = 0; i < got; i++) {
        const bool is_new = i >= WRITE_AT && now[i] == appended[i - WRITE_AT];
        if (!is_new && (i >= sizeof old_data || now[i] != old_data[i])) {
            return false;
        }
    }
    return true;
}

/* What a fresh mount must find after `op`, cut short or not. */
static bool sound_after(struct fat_fs *fs, enum crash_op op)
{
    void *memory = malloc(fat_check_memory(fs));
    struct fat_check report;
    const bool checked = fat_check(fs, memory, false, &report, NULL, NULL) == FAT_OK;
    free(memory);
    if (!checked || report.cross_links != 0 || report.bad_chains != 0 || report.incomplete ||
        !holds(fs, "keep.txt", "keep", 4) || !holds(fs, "d/x.txt", "x", 1)) {
        return false;
    }
    if (op != OP_REWRITE_BELOW && !holds(fs, "hi/f.bin", old_data, sizeof old_data)) {
        return false;
    }
    static uint8_t both[sizeof old_data + sizeof appended];
    memcpy(both, old_data, sizeof old_data);
    memcpy(both + sizeof old_data, appended, sizeof appended);
    struct fat_stat st;
    switch (op) {
    case OP_APPEND:
        return holds(fs, "old.bin", old_data, sizeof old_data) ||
               holds(fs, "old.bin", both, sizeof both);
    case OP_WRITE_AT:
        return written_at(fs);
    case OP_REWRITE:
        return holds(fs, "old.bin", old_data, sizeof old_data) || holds(fs, "old.bin", "", 0) ||
               holds(fs, "old.bin", new_data, sizeof new_data);
    case OP_REWRITE_BELOW:
        return holds(fs, "hi/f.bin", old_data, sizeof old_data) || holds(fs, "hi/f.bin", "", 0) ||
               holds(fs, "hi/f.bin", new_data, sizeof new_data);
    case OP_CREATE:
        return holds(fs, "new.bin", NULL, 0) || holds(fs, "new.bin", "", 0) ||
               holds(fs, "new.bin", new_data, sizeof new_data);
    case OP_MKDIR:
        return fat_stat(fs, "made", &st) == FAT_NOT_FOUND ||
               (fat_stat(fs, "made", &st) == FAT_OK && st.directory && list(fs, "made").count == 0);
    case OP_REMOVE:
        return holds(fs, "old.bin", old_data, sizeof old_data) || holds(fs, "old.bin", NULL, 0);
    case OP_GROW_DIRECTORY:
        /* x.txt and every filler file still listed, whatever grow.bin is. */
        return list(fs, "d").count >= filler_files + 1 &&
               (holds(fs, "d/grow.bin", NULL, 0) || holds(fs, "d/grow.bin", "", 0) ||
                holds(fs, "d/grow.bin", new_data, sizeof new_data));
    }
    return false;
}

/* After an append cut short, or not, the next one goes right after what the
 * file holds, though its chain may already be longer than its size. */
static bool append_after(struct fat_fs *fs)
{
    static uint8_t whole[sizeof old_data + 2 * sizeof appended];
    struct fat_stat st;
    if (fat_stat(fs, "old.bin", &st) != FAT_OK || st.size > sizeof whole - sizeof appended) {
        return false;
    }
    memcpy(whole, old_data, sizeof old_data);
    memcpy(whole + sizeof old_data, appended, sizeof appended);
    memcpy(whole + st.size, appended, sizeof appended);
    return fat_write(fs, "old.bin", appended, sizeof appended, true) == FAT_OK &&
           holds(fs, "old.bin", whole, st.size + (uint32_t)sizeof appended);
}

/* The files every crash test starts from. "d" is filled so that one more
 * entry needs a new cluster of directory entries. */
static void crash_setup(struct fat_fs *fs)
{
    fill_pattern(old_data, sizeof old_data, 1);
    fill_pattern(new_data, sizeof new_data, 2);
    fill_pattern(appended, sizeof appended, 3);
    /* hi/f.bin: in clusters below its directory's, as a file that takes
     * space freed after its directory was made. On the disk, sectors are
     * written back in order of address, so only here would writing the
     * data before the entry go wrong. */
    static uint8_t spacer[8192];
    CHECK_EQ(fat_write(fs, "spacer.bin", spacer, sizeof spacer, false), FAT_OK);
    CHECK_EQ(fat_mkdir(fs, "hi"), FAT_OK);
    CHECK_EQ(fat_remove(fs, "spacer.bin"), FAT_OK);
    struct fat_device d = device();
    CHECK_EQ(fat_mount(fs, &d), FAT_OK); /* the next free cluster is searched from the start */
    CHECK_EQ(fat_write(fs, "hi/f.bin", old_data, sizeof old_data, false), FAT_OK);
    CHECK_EQ(fat_write(fs, "keep.txt", "keep", 4, false), FAT_OK);
    CHECK_EQ(fat_write(fs, "old.bin", old_data, sizeof old_data, false), FAT_OK);
    CHECK_EQ(fat_mkdir(fs, "d"), FAT_OK);
    CHECK_EQ(fat_write(fs, "d/x.txt", "x", 1, false), FAT_OK);
    const uint32_t per_cluster = fat_cluster_bytes(fs) / 32;
    /* ".", "..", x.txt (2 entries: lowercase needs a long name), then 2
     * entries a file, up to one short of full. */
    filler_files = 0;
    for (uint32_t used = 4; used + 2 <= per_cluster - 1; used += 2) {
        char name[16];
        snprintf(name, sizeof name, "d/f%d.txt", filler_files++);
        CHECK_EQ(fat_write(fs, name, "f", 1, false), FAT_OK);
    }
}

static void test_crash_safety(const char *what, int type)
{
    if (type == 32) {
        memset(disk, 0, (size_t)DISK_SECTORS * FAT_SECTOR_SIZE);
        disk_sectors = DISK_SECTORS;
        struct fat_device d = device();
        CHECK_EQ(fat_format(&d, "CRASH"), FAT_OK);
    } else {
        make_small_fat(type);
    }
    struct fat_device d = device();
    struct fat_fs fs;
    CHECK_EQ(fat_mount(&fs, &d), FAT_OK);
    crash_setup(&fs);
    undo_count = 0; /* the starting image: kept */
    flushed_count = 0;
    int failures = 0, trials = 0;
    for (enum crash_op op = OP_APPEND; op <= OP_GROW_DIRECTORY; op++) {
        /* Once in full, to count its writes. */
        CHECK_EQ(fat_mount(&fs, &d), FAT_OK);
        writes_done = 0;
        CHECK_EQ(run_op(&fs, op), FAT_OK);
        const size_t writes = writes_done;
        CHECK_EQ(fat_mount(&fs, &d), FAT_OK);
        CHECK_EQ(sound_after(&fs, op), true);
        CHECK_EQ(fs.mounted_dirty, false); /* finished: marked clean again */
        undo_writes();
        for (size_t n = 0; n < writes; n++) {
            CHECK_EQ(fat_mount(&fs, &d), FAT_OK);
            writes_left = (long)n;
            (void)run_op(&fs, op); /* fails at the cut */
            writes_left = -1;
            CHECK_EQ(fat_mount(&fs, &d), FAT_OK); /* the cache is lost */
            trials++;
            const bool sound = sound_after(&fs, op) && (op != OP_APPEND || append_after(&fs));
            /* Any write at all marks the volume as in use (not FAT12),
             * until the change is whole: its last writes set the clean
             * bit in each FAT copy, the first copy (the one mount reads)
             * first. */
            const bool flagged =
                type == 12 || n == 0 || n > writes - fs.fat_count || fs.mounted_dirty;
            if (!sound || !flagged) {
                if (failures++ < 5) {
                    fprintf(stderr, "%s: %s cut after %zu of %zu writes: %s\n", what,
                            crash_op_names[op], n, writes,
                            !sound ? "volume unsound" : "not marked dirty");
                }
            }
            undo_writes();
            for (int loss = 0; loss < 8; loss++) {
                CHECK_EQ(fat_mount(&fs, &d), FAT_OK);
                writes_left = (long)n + 1; /* the last one only in the disk's cache */
                (void)run_op(&fs, op);
                writes_left = -1;
                lose_disk_cache();
                CHECK_EQ(fat_mount(&fs, &d), FAT_OK);
                trials++;
                if ((!sound_after(&fs, op) || (op == OP_APPEND && !append_after(&fs))) &&
                    failures++ < 5) {
                    fprintf(stderr,
                            "%s: %s cut after %zu of %zu writes, disk cache lost: volume "
                            "unsound\n",
                            what, crash_op_names[op], n + 1, writes);
                }
                undo_writes();
            }
        }
    }
    CHECK_EQ(failures, 0);
    fprintf(stderr, "%s: %d crash points, %d unsound\n", what, trials, failures);
    CHECK_EQ(trials > 30, true); /* the operations did write */
    disk_sectors = DISK_SECTORS;
}

/* Damaged volumes: a few random bytes of the boot sector, the FATs and the
 * directories changed, then everything the kernel does with a disk. Any
 * result will do, but it must come, with no access outside the memory given
 * (the sanitizers) or past the end of the disk. */
static bool outside;

static bool strict_read(void *context, uint64_t lba, uint32_t count, void *buffer)
{
    outside |= lba >= disk_sectors || count > disk_sectors - lba;
    return !outside && disk_read(context, lba, count, buffer);
}

static bool strict_write(void *context, uint64_t lba, uint32_t count, const void *buffer)
{
    outside |= lba >= disk_sectors || count > disk_sectors - lba;
    return !outside && disk_write(context, lba, count, buffer);
}

static void add_length(void *context, const char *name, bool directory, uint32_t size)
{
    (void)directory;
    (void)size;
    *(size_t *)context += strlen(name);
}

static void test_damaged(int type, int rounds)
{
    struct fat_device d = device();
    if (type == 32) {
        memset(disk, 0, (size_t)DISK_SECTORS * FAT_SECTOR_SIZE);
        CHECK_EQ(fat_format(&d, "DAMAGED"), FAT_OK);
    } else {
        make_small_fat(type);
    }
    d = (struct fat_device){NULL, strict_read, strict_write, disk_sectors, disk_flush};
    struct fat_fs fs;
    CHECK_EQ(fat_mount(&fs, &d), FAT_OK);
    crash_setup(&fs);
    undo_count = flushed_count = 0;
    int mounted = 0;
    static uint8_t buffer[70000];
    for (int round = 0; round < rounds; round++) {
        CHECK_EQ(fat_mount(&fs, &d), FAT_OK);
        /* Sectors worth damaging: the boot sector, either FAT's first, the
         * root and the first clusters. */
        const uint64_t places[] = {0, fs.reserved_sectors, fs.reserved_sectors + fs.fat_sectors,
                                   fs.root_start, fs.data_start + (uint64_t)(rand() % 40)};
        for (int n = 1 + rand() % 4; n > 0; n--) {
            uint8_t sector[FAT_SECTOR_SIZE];
            const uint64_t lba = places[(size_t)rand() % (sizeof places / sizeof places[0])];
            disk_read(NULL, lba, 1, sector);
            const size_t at = (size_t)rand() % (lba == 0 ? 90 : FAT_SECTOR_SIZE);
            sector[at] = (uint8_t)(rand() % 3 == 0 ? 0xff : rand());
            disk_write(NULL, lba, 1, sector);
        }
        if (fat_mount(&fs, &d) == FAT_OK) {
            mounted++;
            struct fat_check report;
            uint32_t got;
            void *memory = malloc(fat_check_memory(&fs));
            (void)fat_check(&fs, memory, false, &report, NULL, NULL);
            size_t names = 0;
            (void)fat_list(&fs, "/", add_length, &names);
            (void)fat_list(&fs, "d", add_length, &names);
            (void)fat_read(&fs, "old.bin", 100, buffer, sizeof buffer, &got);
            static uint32_t queue[FAT_TREE_QUEUE];
            (void)fat_tree_clusters(&fs, "/", queue, &got);
            for (enum crash_op op = OP_APPEND; op <= OP_GROW_DIRECTORY; op++) {
                (void)run_op(&fs, op);
            }
            (void)fat_check(&fs, memory, true, &report, NULL, NULL);
            free(memory);
        }
        undo_writes();
    }
    CHECK_EQ(outside, false);
    CHECK_EQ(mounted > rounds / 2, true);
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
        test_read_runs();
        test_small_fat(12);
        test_small_fat(16);
        test_check();
        test_corrupt_start_cluster();
        test_check_incomplete();
        test_directory_loop();
        test_tree();
        test_write_at(32);
        test_write_at(16);
        test_write_at(12);
        test_crash_safety("FAT32", 32);
        test_crash_safety("FAT16", 16);
        test_crash_safety("FAT12", 12);
        test_damaged(12, 2000);
        test_damaged(16, 2000);
        test_damaged(32, 100); /* slower: each check reads a 1 MiB FAT */
    }
    free(disk);
    UNIT_TEST_MAIN_END("fat");
}
