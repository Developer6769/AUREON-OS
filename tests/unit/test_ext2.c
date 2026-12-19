/*
 * tests/unit/test_ext2.c - lib/ext2.c on images mke2fs made
 * (tests/unit/make_ext2_images.sh), with 1 KiB and 4 KiB blocks: files
 * through direct, single and double indirect blocks, a hole, nested
 * directories, the errors; then thousands of damaged copies, which must
 * give errors and never a read outside a buffer (ASan/UBSan watch).
 */
#include "lib/ext2.h"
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
    return (struct ext2_device){image, read_image, image->size / EXT2_SECTOR_SIZE};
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

int main(void)
{
    check_image("build/unit/ext2-1k.img");
    check_image("build/unit/ext2-4k.img");
    fuzz("build/unit/ext2-1k.img", 3000);
    fuzz("build/unit/ext2-4k.img", 1000);
    UNIT_TEST_MAIN_END("ext2");
}
