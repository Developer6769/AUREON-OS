/*
 * tests/unit/test_ext2.c - lib/fs/ext2.c on images mke2fs made
 * (tests/unit/make_ext2_images.sh), with 1 KiB and 4 KiB blocks: files
 * through direct, single and double indirect blocks, a hole, nested
 * directories, the errors; then thousands of damaged copies, which must
 * give errors and never a read outside a buffer (ASan/UBSan watch).
 *
 * Changes are checked three ways: read back against a copy in memory; by
 * e2fsck, which must find nothing to say; and cut short after every write,
 * some of the last ones lost, where each file must be as it was or as it was
 * to be.
 */
#include "lib/fs/ext2.h"
#include "unit_test.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct image {
    uint8_t *bytes;
    size_t size;
};

static bool read_image(void *context, uint64_t lba, uint32_t count, void *buffer)
{
    const struct image *image = context;
    const uint64_t start = lba * EXT2_SECTOR_SIZE;
    const uint64_t length = (uint64_t)count * EXT2_SECTOR_SIZE;
    if (start > image->size || length > image->size - start) {
        return false;
    }
    memcpy(buffer, image->bytes + start, length);
    return true;
}

static struct image load(const char *path)
{
    struct image image = {NULL, 0};
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        fprintf(stderr, "test_ext2: cannot open %s (made by make_ext2_images.sh)\n", path);
        exit(1);
    }
    fseek(f, 0, SEEK_END);
    image.size = (size_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    image.bytes = malloc(image.size);
    if (image.bytes == NULL || fread(image.bytes, 1, image.size, f) != image.size) {
        exit(1);
    }
    fclose(f);
    return image;
}

static struct ext2_device device_for(struct image *image)
{
    return (struct ext2_device){image, read_image, image->size / EXT2_SECTOR_SIZE, NULL, NULL};
}

struct names {
    char text[512];
    int count;
};

static void collect(void *context, const char *name, bool directory, uint64_t size)
{
    (void)size;
    struct names *n = context;
    strncat(n->text, name, sizeof n->text - strlen(n->text) - 3);
    strcat(n->text, directory ? "/ " : " ");
    n->count++;
}

static void count_names(void *context, const char *name, bool directory, uint64_t size)
{
    (void)name;
    (void)directory;
    (void)size;
    ((struct names *)context)->count++;
}

static uint8_t big_byte(uint64_t i)
{
    return (uint8_t)((i * 7 + i / 251) & 0xff);
}

static struct ext2_fs fs; /* large: a block of scratch */

static void check_image(const char *path)
{
    struct image image = load(path);
    const struct ext2_device device = device_for(&image);
    CHECK_EQ(ext2_mount(&fs, &device), EXT2_OK);
    CHECK_EQ(strcmp(fs.label, "AUREON-EXT2"), 0);

    struct ext2_stat st;
    CHECK_EQ(ext2_stat(&fs, "/hello.txt", &st), EXT2_OK);
    CHECK_EQ(st.directory, false);
    CHECK_EQ(st.size, 11);
    CHECK_EQ(ext2_stat(&fs, "/docs/deep", &st), EXT2_OK);
    CHECK_EQ(st.directory, true);
    CHECK_EQ(ext2_stat(&fs, "/", &st), EXT2_OK);
    CHECK_EQ(st.directory, true);
    CHECK_EQ(ext2_stat(&fs, "/nope", &st), EXT2_NOT_FOUND);
    CHECK_EQ(ext2_stat(&fs, "/hello.txt/x", &st), EXT2_NOT_DIRECTORY);

    char text[64] = {0};
    uint32_t done = 0;
    CHECK_EQ(ext2_read(&fs, "/hello.txt", 0, text, sizeof text, &done), EXT2_OK);
    CHECK_EQ(done, 11);
    CHECK_EQ(memcmp(text, "hello ext2\n", 11), 0);
    CHECK_EQ(ext2_read(&fs, "//docs//deep/note.txt", 2, text, 3, &done), EXT2_OK);
    CHECK_EQ(done, 3);
    CHECK_EQ(memcmp(text, "ste", 3), 0);
    CHECK_EQ(ext2_read(&fs, "/docs", 0, text, 1, &done), EXT2_IS_DIRECTORY);

    /* All of big.bin in odd-sized pieces, then its last bytes. */
    static uint8_t big[300000];
    uint64_t total = 0;
    while (total < sizeof big) {
        CHECK_EQ(ext2_read(&fs, "/big.bin", total, big + total, 7777, &done), EXT2_OK);
        if (done == 0) {
            break;
        }
        total += done;
    }
    CHECK_EQ(total, sizeof big);
    uint64_t wrong = 0;
    for (uint64_t i = 0; i < sizeof big; i++) {
        wrong += big[i] != big_byte(i);
    }
    CHECK_EQ(wrong, 0);
    CHECK_EQ(ext2_read(&fs, "/big.bin", 299990, big, 100, &done), EXT2_OK);
    CHECK_EQ(done, 10);
    CHECK_EQ(ext2_read(&fs, "/big.bin", 400000, big, 100, &done), EXT2_OK);
    CHECK_EQ(done, 0);

    /* The hole reads as zeros, with "end" after it. */
    static uint8_t sparse[100003];
    CHECK_EQ(ext2_read(&fs, "/sparse.bin", 0, sparse, sizeof sparse, &done), EXT2_OK);
    CHECK_EQ(done, sizeof sparse);
    CHECK_EQ(memcmp(sparse, "start", 5), 0);
    uint64_t nonzero = 0;
    for (size_t i = 5; i < 100000; i++) {
        nonzero += sparse[i] != 0;
    }
    CHECK_EQ(nonzero, 0);
    CHECK_EQ(memcmp(sparse + 100000, "end", 3), 0);

    struct names names = {{0}, 0};
    CHECK_EQ(ext2_list(&fs, "/", collect, &names), EXT2_OK);
    CHECK_EQ(strstr(names.text, "hello.txt ") != NULL, true);
    CHECK_EQ(strstr(names.text, "docs/ ") != NULL, true);
    CHECK_EQ(strstr(names.text, "big.bin ") != NULL, true);
    CHECK_EQ(strstr(names.text, "lost+found/ ") != NULL, true);
    CHECK_EQ(names.count, 5);
    struct names deep = {{0}, 0};
    CHECK_EQ(ext2_list(&fs, "/docs/deep", collect, &deep), EXT2_OK);
    CHECK_EQ(strcmp(deep.text, "note.txt "), 0);
    CHECK_EQ(ext2_list(&fs, "/hello.txt", collect, &deep), EXT2_NOT_DIRECTORY);

    /* A directory entry whose record runs past its block: refused, never
     * read (the scratch block is 4 KiB, so ASan alone would not see it). */
    for (size_t at = 8; at + 9 <= image.size; at++) {
        if (memcmp(image.bytes + at, "hello.txt", 9) == 0 && image.bytes[at - 2] == 9) {
            const uint8_t saved[2] = {image.bytes[at - 4], image.bytes[at - 3]};
            image.bytes[at - 4] = 0x00;
            image.bytes[at - 3] = 0x40; /* 16 KiB */
            struct names broken = {{0}, 0};
            CHECK_EQ(ext2_list(&fs, "/", collect, &broken), EXT2_CORRUPT);
            CHECK_EQ(ext2_stat(&fs, "/zzz", &st), EXT2_CORRUPT);
            image.bytes[at - 4] = saved[0];
            image.bytes[at - 3] = saved[1];
            break;
        }
    }
    CHECK_EQ(ext2_stat(&fs, "/zzz", &st), EXT2_NOT_FOUND);

    /* Not ext2: no magic number. */
    struct image blank = {calloc(1, image.size), image.size};
    const struct ext2_device blank_device = device_for(&blank);
    CHECK_EQ(ext2_mount(&fs, &blank_device), EXT2_NOT_EXT2);
    free(blank.bytes);
    free(image.bytes);
}

static uint32_t seed = 12345;

static uint32_t next_random(void)
{
    seed = seed * 1103515245u + 12345u;
    return seed >> 8;
}

static void visit_nothing(void *context, const char *name, bool directory, uint64_t size)
{
    (void)context;
    (void)name;
    (void)directory;
    (void)size;
}

/* Damaged copies: bytes changed in the metadata (the first 64 KiB) or
 * anywhere. Whatever happens must stay in bounds and end. */
static void fuzz(const char *path, int rounds)
{
    struct image original = load(path);
    struct image copy = {malloc(original.size), original.size};
    int mounted = 0;
    for (int round = 0; round < rounds; round++) {
        memcpy(copy.bytes, original.bytes, original.size);
        const int changes = 1 + (int)(next_random() % 16);
        for (int c = 0; c < changes; c++) {
            const size_t span = next_random() % 4 == 0 ? copy.size : 65536;
            copy.bytes[next_random() % span] = (uint8_t)next_random();
        }
        const struct ext2_device device = device_for(&copy);
        if (ext2_mount(&fs, &device) != EXT2_OK) {
            continue;
        }
        mounted++;
        static const char *const paths[] = {
            "/", "/hello.txt", "/docs", "/docs/deep/note.txt", "/big.bin", "/sparse.bin"};
        static uint8_t buffer[8192];
        for (size_t i = 0; i < sizeof paths / sizeof paths[0]; i++) {
            struct ext2_stat st;
            uint32_t done;
            (void)ext2_stat(&fs, paths[i], &st);
            (void)ext2_list(&fs, paths[i], visit_nothing, NULL);
            (void)ext2_read(&fs, paths[i], next_random() % 300000, buffer, sizeof buffer, &done);
            CHECK_EQ(done <= sizeof buffer, true);
        }
    }
    /* Most damage is away from the superblock: most copies still mount. */
    CHECK_EQ(mounted > rounds / 4, true);
    free(copy.bytes);
    free(original.bytes);
}

/* ---- Changes ------------------------------------------------------------ */

/* The writes of a change, to replay some of them. */
#define LOG_MAX 4096
static struct {
    uint64_t lba;
    uint32_t count;
    int flushes; /* before it */
    uint8_t *data;
} written[LOG_MAX];
static int log_length = -1; /* -1: not logging */
static int flushes;
static int writes_left = -1; /* then they fail; -1: never */

static bool write_image(void *context, uint64_t lba, uint32_t count, const void *buffer)
{
    struct image *image = context;
    const uint64_t start = lba * EXT2_SECTOR_SIZE;
    const size_t length = (size_t)count * EXT2_SECTOR_SIZE;
    if (start > image->size || length > image->size - start || writes_left == 0) {
        return false;
    }
    writes_left -= writes_left > 0;
    memcpy(image->bytes + start, buffer, length);
    if (log_length >= 0 && log_length < LOG_MAX) {
        written[log_length].lba = lba;
        written[log_length].count = count;
        written[log_length].flushes = flushes;
        written[log_length].data = malloc(length);
        memcpy(written[log_length++].data, buffer, length);
    }
    return true;
}

static bool flush_image(void *context)
{
    (void)context;
    flushes++;
    return true;
}

static struct ext2_device writable(struct image *image)
{
    return (struct ext2_device){image, read_image, image->size / EXT2_SECTOR_SIZE, write_image,
                                flush_image};
}

static void mount_writable(struct image *image)
{
    const struct ext2_device device = writable(image);
    CHECK_EQ(ext2_mount(&fs, &device), EXT2_OK);
    fs.now = 1798000000; /* December 2026 */
}

/* e2fsck's exit status: 0 for a volume it has nothing to say about. With
 * `fix`, the image is as it left it. */
static int fsck(struct image *image, bool fix)
{
    static const char path[] = "build/unit/ext2-check.img";
    FILE *f = fopen(path, "wb");
    if (f == NULL || fwrite(image->bytes, 1, image->size, f) != image->size || fclose(f) != 0) {
        return -1;
    }
    char command[128];
    snprintf(command, sizeof command, "e2fsck -f%c %s > build/unit/ext2-check.log 2>&1",
             fix ? 'y' : 'n', path);
    const int status = system(command);
    if (fix) {
        struct image fixed = load(path);
        memcpy(image->bytes, fixed.bytes, image->size);
        free(fixed.bytes);
    }
    return status < 0 ? status : status >> 8;
}

/* Whether the file holds these bytes and no more. */
static bool holds(const char *path, const uint8_t *data, uint32_t size)
{
    struct ext2_stat st;
    if (ext2_stat(&fs, path, &st) != EXT2_OK || st.directory || st.size != size) {
        return false;
    }
    uint8_t *got = malloc(size + 1);
    uint32_t done = 0;
    const bool same = ext2_read(&fs, path, 0, got, size + 1, &done) == EXT2_OK && done == size &&
                      memcmp(got, data, size) == 0;
    free(got);
    return same;
}

#define FILES    8
#define FILE_MAX 400000
static struct {
    char path[32];
    bool exists;
    uint32_t size;
    uint8_t data[FILE_MAX];
} model[FILES];
static uint8_t bytes[FILE_MAX];

/* Files written, added to, written in the middle or past the end, removed. */
static void random_changes(const char *path, int rounds)
{
    struct image image = load(path);
    mount_writable(&image);
    CHECK_EQ(fs.writable, true);
    CHECK_EQ(ext2_mkdir(&fs, "/w", 7), EXT2_OK);
    /* The small volume gets full now and then. */
    static uint8_t filler[2 << 20];
    if (fs.block_size == 1024) {
        CHECK_EQ(ext2_write(&fs, "/filler", filler, sizeof filler, false, 0), EXT2_OK);
    }
    const uint32_t free_blocks = fs.free_blocks, free_inodes = fs.free_inodes;
    for (int i = 0; i < FILES; i++) {
        snprintf(model[i].path, sizeof model[i].path, i % 2 == 0 ? "/w/file%d" : "/file%d", i);
        model[i].exists = false;
        model[i].size = 0;
    }
    int refused = 0;
    for (int round = 0; round < rounds; round++) {
        const int i = (int)(next_random() % FILES);
        const uint32_t kind = next_random() % 8;
        const uint32_t most = next_random() % 4 == 0 ? FILE_MAX : 5000;
        const uint32_t size = next_random() % most;
        for (uint32_t b = 0; b < size; b++) {
            bytes[b] = (uint8_t)next_random();
        }
        enum ext2_result r;
        if (kind < 3) {
            r = ext2_write(&fs, model[i].path, bytes, size, false, 7);
            if (r == EXT2_OK) {
                memcpy(model[i].data, bytes, size);
                model[i].size = size;
                model[i].exists = true;
            }
        } else if (kind == 3) {
            r = ext2_remove(&fs, model[i].path);
            CHECK_EQ(r, model[i].exists ? EXT2_OK : EXT2_NOT_FOUND);
            model[i].exists = false;
            model[i].size = 0;
        } else {
            const bool append = kind < 6;
            const uint32_t at = append ? model[i].size : next_random() % FILE_MAX;
            const uint32_t n = size < FILE_MAX - at ? size : FILE_MAX - at;
            r = append ? ext2_write(&fs, model[i].path, bytes, n, true, 7)
                       : ext2_write_at(&fs, model[i].path, at, bytes, n);
            CHECK_EQ(!append && !model[i].exists ? r == EXT2_NOT_FOUND
                                                 : r == EXT2_OK || r == EXT2_FULL,
                     true);
            if (r == EXT2_OK && n > 0) {
                if (at > model[i].size) {
                    memset(model[i].data + model[i].size, 0, at - model[i].size);
                }
                memcpy(model[i].data + at, bytes, n);
                model[i].size = at + n > model[i].size ? at + n : model[i].size;
            }
            model[i].exists = model[i].exists || (append && r == EXT2_OK);
        }
        refused += r == EXT2_FULL;
        CHECK_EQ(fs.writable, true);
        if (round % 10 == 9) {
            for (int f = 0; f < FILES; f++) {
                struct ext2_stat st;
                CHECK_EQ(model[f].exists ? holds(model[f].path, model[f].data, model[f].size)
                                         : ext2_stat(&fs, model[f].path, &st) == EXT2_NOT_FOUND,
                         true);
            }
        }
        if (round % 40 == 39) {
            CHECK_EQ(fsck(&image, false), 0);
            mount_writable(&image); /* and nothing was only in memory */
        }
    }
    CHECK_EQ(refused > 0, fs.block_size == 1024);
    /* All of them gone, every block and inode is back. */
    for (int i = 0; i < FILES; i++) {
        (void)ext2_remove(&fs, model[i].path);
    }
    CHECK_EQ(fs.free_blocks, free_blocks);
    CHECK_EQ(fs.free_inodes, free_inodes);
    CHECK_EQ(fsck(&image, false), 0);
    free(image.bytes);
}

static void check_owned(void)
{
    /* What a user owns, wherever it is: contents, pointers, and its inodes. */
    static const uint8_t many[100 * 1024];
    const uint64_t each = fs.blocks_count / fs.inodes_count + 1;
    const uint64_t data = sizeof many / fs.block_size;
    uint64_t owned;
    CHECK_EQ(ext2_owned_blocks(&fs, 70001, &owned), EXT2_OK);
    CHECK_EQ(owned, 0);
    CHECK_EQ(ext2_mkdir(&fs, "/theirs", 70001), EXT2_OK);
    CHECK_EQ(ext2_write(&fs, "/theirs/many", many, sizeof many, false, 70001), EXT2_OK);
    CHECK_EQ(ext2_write(&fs, "/theirs/none", "", 0, false, 70001), EXT2_OK);
    CHECK_EQ(ext2_owned_blocks(&fs, 70001, &owned), EXT2_OK);
    CHECK_EQ(owned, 3 * each + 1 + data + 1); /* a directory's block, one of pointers */
    CHECK_EQ(ext2_owned_blocks(&fs, 70001 - 65536, &owned), EXT2_OK);
    CHECK_EQ(owned, 0);
    CHECK_EQ(ext2_remove(&fs, "/theirs/many"), EXT2_OK);
    CHECK_EQ(ext2_remove(&fs, "/theirs/none"), EXT2_OK);
    CHECK_EQ(ext2_remove(&fs, "/theirs"), EXT2_OK);
    CHECK_EQ(ext2_owned_blocks(&fs, 70001, &owned), EXT2_OK);
    CHECK_EQ(owned, 0);
}

static void check_changes(const char *path)
{
    struct image image = load(path);
    mount_writable(&image);
    struct ext2_stat st;

    /* Owners and bits, with user ids past 16 bits. */
    CHECK_EQ(ext2_write(&fs, "/mine", "abc", 3, false, 70000), EXT2_OK);
    CHECK_EQ(ext2_stat(&fs, "/mine", &st), EXT2_OK);
    CHECK_EQ(st.uid, 70000);
    CHECK_EQ(st.mode, 0644);
    CHECK_EQ(ext2_set_owner(&fs, "/mine", 5, 0600), EXT2_OK);
    CHECK_EQ(ext2_write(&fs, "/mine", "def", 3, true, 9), EXT2_OK);
    CHECK_EQ(ext2_stat(&fs, "/mine", &st), EXT2_OK);
    CHECK_EQ(st.uid, 5);
    CHECK_EQ(st.mode, 0600);
    CHECK_EQ(holds("/mine", (const uint8_t *)"abcdef", 6), true);

    check_owned();

    /* What is refused changes nothing: not one write. */
    log_length = 0;
    CHECK_EQ(ext2_write(&fs, "/docs", "x", 1, false, 0), EXT2_IS_DIRECTORY);
    CHECK_EQ(ext2_write(&fs, "/", "x", 1, false, 0), EXT2_BAD_NAME);
    CHECK_EQ(ext2_write(&fs, "/nope/x", "x", 1, false, 0), EXT2_NOT_FOUND);
    CHECK_EQ(ext2_write(&fs, "/mine/x", "x", 1, false, 0), EXT2_NOT_DIRECTORY);
    CHECK_EQ(ext2_write(&fs, "/docs/..", "x", 1, false, 0), EXT2_BAD_NAME);
    CHECK_EQ(ext2_write_at(&fs, "/mine", 0x7ffffff0u, "x", 100), EXT2_TOO_BIG);
    CHECK_EQ(ext2_mkdir(&fs, "/", 0), EXT2_EXISTS);
    CHECK_EQ(ext2_mkdir(&fs, "/mine", 0), EXT2_EXISTS);
    CHECK_EQ(ext2_remove(&fs, "/docs"), EXT2_NOT_EMPTY);
    CHECK_EQ(ext2_remove(&fs, "/"), EXT2_BAD_NAME);
    CHECK_EQ(ext2_remove(&fs, "/nope"), EXT2_NOT_FOUND);
    char name[300];
    memset(name, 'n', sizeof name);
    name[0] = '/';
    name[257] = '\0'; /* 256 of them */
    CHECK_EQ(ext2_write(&fs, name, "x", 1, false, 0), EXT2_BAD_NAME);
    CHECK_EQ(log_length, 0);
    log_length = -1;
    name[256] = '\0'; /* 255 */
    CHECK_EQ(ext2_write(&fs, name, "x", 1, false, 0), EXT2_OK);
    CHECK_EQ(holds(name, (const uint8_t *)"x", 1), true);
    CHECK_EQ(ext2_remove(&fs, name), EXT2_OK);

    /* One name of two; then the other, which takes the attributes along. */
    const uint32_t inodes = fs.free_inodes;
    CHECK_EQ(ext2_write(&fs, "/docs/hard.txt", "both", 4, false, 0), EXT2_OK);
    CHECK_EQ(holds("/docs/deep/note.txt", (const uint8_t *)"both", 4), true);
    CHECK_EQ(ext2_remove(&fs, "/docs/hard.txt"), EXT2_OK);
    CHECK_EQ(holds("/docs/deep/note.txt", (const uint8_t *)"both", 4), true);
    CHECK_EQ(fs.free_inodes, inodes);
    CHECK_EQ(fsck(&image, false), 0);
    CHECK_EQ(ext2_remove(&fs, "/docs/deep/note.txt"), EXT2_OK);
    CHECK_EQ(ext2_remove(&fs, "/docs/deep"), EXT2_OK);
    CHECK_EQ(ext2_write(&fs, "/docs/short-link", "x", 1, false, 0), EXT2_UNSUPPORTED);
    CHECK_EQ(ext2_remove(&fs, "/docs/short-link"), EXT2_OK);
    CHECK_EQ(ext2_remove(&fs, "/docs/long-link"), EXT2_OK);
    CHECK_EQ(ext2_remove(&fs, "/big.bin"), EXT2_OK);
    CHECK_EQ(ext2_remove(&fs, "/sparse.bin"), EXT2_OK);
    CHECK_EQ(fsck(&image, false), 0);

    /* A directory with an htree: more names, then none. */
    for (int i = 0; i < 100; i++) {
        snprintf(name, sizeof name, "/docs/many/another-long-name-%d", i);
        CHECK_EQ(i % 3 == 0 ? ext2_mkdir(&fs, name, 1) : ext2_write(&fs, name, "", 0, false, 1),
                 EXT2_OK);
    }
    struct names many = {{0}, 0};
    CHECK_EQ(ext2_list(&fs, "/docs/many", count_names, &many), EXT2_OK);
    CHECK_EQ(many.count, 400);
    CHECK_EQ(fsck(&image, false), 0);
    for (int i = 0; i < 100; i++) {
        snprintf(name, sizeof name, "/docs/many/another-long-name-%d", i);
        CHECK_EQ(ext2_remove(&fs, name), EXT2_OK);
    }
    for (int i = 1; i <= 300; i++) {
        snprintf(name, sizeof name, "/docs/many/a-file-with-a-long-name-%d", i);
        CHECK_EQ(ext2_remove(&fs, name), EXT2_OK);
    }
    CHECK_EQ(ext2_remove(&fs, "/docs/many"), EXT2_OK);
    CHECK_EQ(ext2_remove(&fs, "/docs"), EXT2_OK);
    CHECK_EQ(fsck(&image, false), 0);

    /* A disk that fails: an error, and no more changes; what was there can
     * still be read. */
    writes_left = 4;
    CHECK_EQ(ext2_write(&fs, "/mine", bytes, 50000, false, 0), EXT2_IO_ERROR);
    writes_left = -1;
    CHECK_EQ(ext2_write(&fs, "/mine", "x", 1, false, 0), EXT2_READ_ONLY);
    CHECK_EQ(holds("/mine", (const uint8_t *)"abcdef", 6), true);
    mount_writable(&image);
    CHECK_EQ(fs.clean, false);
    CHECK_EQ(ext2_mkdir(&fs, "/new", 0), EXT2_READ_ONLY);
    CHECK_EQ(ext2_remove(&fs, "/mine"), EXT2_READ_ONLY);
    CHECK_EQ(fsck(&image, true) <= 1, true);
    mount_writable(&image);
    CHECK_EQ(ext2_remove(&fs, "/mine"), EXT2_OK);

    /* A feature that writing would have to know (metadata checksums). */
    image.bytes[1024 + 101] |= 0x04;
    mount_writable(&image);
    CHECK_EQ(fs.clean, true);
    CHECK_EQ(ext2_mkdir(&fs, "/new", 0), EXT2_READ_ONLY);
    free(image.bytes);
}

/* A change to /target, whose contents are the first 20000 of `bytes`. */
enum change { REPLACE, APPEND, REMOVE, CREATE, MAKE_DIRECTORY, CHANGES };

static enum ext2_result do_change(enum change change)
{
    switch (change) {
    case REPLACE:
        return ext2_write(&fs, "/target", bytes + 20000, 30000, false, 0);
    case APPEND:
        return ext2_write(&fs, "/target", bytes + 20000, 30000, true, 0);
    case REMOVE:
        return ext2_remove(&fs, "/target");
    case CREATE:
        return ext2_write(&fs, "/other", bytes, 30000, false, 0);
    default:
        return ext2_mkdir(&fs, "/other", 0);
    }
}

static bool before_or_after(enum change change)
{
    struct ext2_stat st;
    const bool old = holds("/target", bytes, 20000);
    const enum ext2_result other = ext2_stat(&fs, "/other", &st);
    switch (change) {
    case REPLACE:
        return old || holds("/target", bytes + 20000, 30000);
    case APPEND:
        return old || holds("/target", bytes, 50000);
    case REMOVE:
        return old || ext2_stat(&fs, "/target", &st) == EXT2_NOT_FOUND;
    case CREATE:
        return old && (other == EXT2_NOT_FOUND || holds("/other", bytes, 30000));
    default:
        return old && (other == EXT2_NOT_FOUND || (other == EXT2_OK && st.directory));
    }
}

/* The power goes after `cut` of the change's writes. What was flushed is on
 * the disk; of the writes since, each may be or not. */
static void cut_short(const char *path)
{
    struct image base = load(path);
    for (uint32_t i = 0; i < sizeof bytes; i++) {
        bytes[i] = (uint8_t)next_random();
    }
    mount_writable(&base);
    CHECK_EQ(ext2_write(&fs, "/target", bytes, 20000, false, 0), EXT2_OK);
    struct image copy = {malloc(base.size), base.size};
    for (enum change change = 0; change < CHANGES; change++) {
        memcpy(copy.bytes, base.bytes, base.size);
        mount_writable(&copy);
        log_length = 0;
        CHECK_EQ(do_change(change), EXT2_OK);
        const int length = log_length;
        log_length = -1;
        CHECK_EQ(length > 5 && length < LOG_MAX, true);
        CHECK_EQ(fsck(&copy, false), 0);
        for (int cut = 0; cut <= length; cut++) {
            memcpy(copy.bytes, base.bytes, base.size);
            const bool lose = next_random() % 2 == 0;
            for (int i = 0; i < cut; i++) {
                const bool safe = cut < length && written[i].flushes < written[cut].flushes;
                if (safe || cut == length || !lose || next_random() % 2 == 0) {
                    memcpy(copy.bytes + written[i].lba * EXT2_SECTOR_SIZE, written[i].data,
                           (size_t)written[i].count * EXT2_SECTOR_SIZE);
                }
            }
            mount_writable(&copy);
            CHECK_EQ(before_or_after(change), true);
            CHECK_EQ(holds("/hello.txt", (const uint8_t *)"hello ext2\n", 11), true);
            /* Marked by the first write, until the last. */
            CHECK_EQ(cut > 1 && cut < length && fs.writable, false);
            CHECK_EQ(fsck(&copy, true) <= 1, true);
            mount_writable(&copy);
            CHECK_EQ(fs.writable, true);
            CHECK_EQ(before_or_after(change), true);
        }
        for (int i = 0; i < length; i++) {
            free(written[i].data);
        }
    }
    free(copy.bytes);
    free(base.bytes);
}

/* Changes to damaged volumes: an error or not, but in bounds, and an end. */
static void fuzz_changes(const char *path, int rounds)
{
    struct image original = load(path);
    struct image copy = {malloc(original.size), original.size};
    int changed = 0;
    for (int round = 0; round < rounds; round++) {
        memcpy(copy.bytes, original.bytes, original.size);
        const int changes = 1 + (int)(next_random() % 16);
        for (int c = 0; c < changes; c++) {
            const size_t span = next_random() % 4 == 0 ? copy.size : 65536;
            copy.bytes[next_random() % span] = (uint8_t)next_random();
        }
        const struct ext2_device device = writable(&copy);
        if (ext2_mount(&fs, &device) != EXT2_OK) {
            continue;
        }
        static const char *const paths[] = {"/hello.txt", "/docs/deep/note.txt",
                                            "/big.bin",   "/sparse.bin",
                                            "/new",       "/docs/many/new"};
        for (int i = 0; i < 12; i++) {
            const char *target = paths[next_random() % (sizeof paths / sizeof paths[0])];
            const uint32_t size = next_random() % 40000;
            enum ext2_result r;
            switch (next_random() % 5) {
            case 0:
                r = ext2_remove(&fs, target);
                break;
            case 1:
                r = ext2_mkdir(&fs, target, 0);
                break;
            case 2:
                r = ext2_write_at(&fs, target, next_random() % 5000000, bytes, size);
                break;
            default:
                r = ext2_write(&fs, target, bytes, size, next_random() % 2 == 0, 0);
                break;
            }
            changed += r == EXT2_OK;
        }
    }
    CHECK_EQ(changed > rounds, true);
    free(copy.bytes);
    free(original.bytes);
}

int main(void)
{
    check_image("build/unit/ext2-1k.img");
    check_image("build/unit/ext2-4k.img");
    fuzz("build/unit/ext2-1k.img", 3000);
    fuzz("build/unit/ext2-4k.img", 1000);
    check_changes("build/unit/ext2-1k.img");
    check_changes("build/unit/ext2-4k.img");
    random_changes("build/unit/ext2-1k.img", 600);
    random_changes("build/unit/ext2-4k.img", 400);
    cut_short("build/unit/ext2-1k.img");
    cut_short("build/unit/ext2-4k.img");
    fuzz_changes("build/unit/ext2-1k.img", 2000);
    fuzz_changes("build/unit/ext2-4k.img", 1000);
    UNIT_TEST_MAIN_END("ext2");
}
