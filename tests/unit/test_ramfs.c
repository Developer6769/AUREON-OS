/*
 * tests/unit/test_ramfs.c - Host tests for lib/fs/ramfs.c, on malloc. Leak
 * checking (ASan) catches anything not freed by ramfs_destroy().
 */
#include "lib/fs/ramfs.h"
#include "unit_test.h"

#include <stdlib.h>
#include <string.h>

/* malloc that can be told to fail after `allowed` more calls. */
static long allowed = -1;
static long alloc_calls;
static void *test_alloc(size_t size)
{
    alloc_calls++;
    if (allowed == 0) {
        return NULL;
    }
    if (allowed > 0) {
        allowed--;
    }
    return malloc(size);
}

static void check_path(const struct ramfs_node *node, const char *expected)
{
    char path[128];
    ramfs_path(node, path, sizeof path);
    if (strcmp(path, expected) != 0) {
        fprintf(stderr, "    path is \"%s\", expected \"%s\"\n", path, expected);
    }
    CHECK_EQ(strcmp(path, expected), 0);
}

static void test_tree(void)
{
    struct ramfs fs;
    CHECK_EQ(ramfs_init(&fs, test_alloc, free), RAMFS_OK);
    struct ramfs_node *root = fs.root;
    check_path(root, "/");
    CHECK_EQ(ramfs_mkdir(&fs, root, "docs"), RAMFS_OK);
    CHECK_EQ(ramfs_mkdir(&fs, root, "/docs/notes/"), RAMFS_OK);
    CHECK_EQ(ramfs_mkdir(&fs, root, "docs"), RAMFS_EXISTS);
    CHECK_EQ(ramfs_mkdir(&fs, root, "missing/x"), RAMFS_NOT_FOUND);
    CHECK_EQ(ramfs_mkdir(&fs, root, ".."), RAMFS_EXISTS);
    CHECK_EQ(ramfs_mkdir(&fs, root, "a\tb"), RAMFS_BAD_NAME);
    CHECK_EQ(ramfs_mkdir(&fs, root, "12345678901234567890123456789012"), RAMFS_BAD_NAME);
    CHECK_EQ(ramfs_mkdir(&fs, root, "1234567890123456789012345678901"), RAMFS_OK);

    struct ramfs_node *docs = ramfs_lookup(&fs, root, "docs", NULL);
    CHECK_EQ(docs != NULL, true);
    struct ramfs_node *notes = ramfs_lookup(&fs, docs, "./notes", NULL);
    check_path(notes, "/docs/notes");
    CHECK_EQ(ramfs_lookup(&fs, notes, "../..", NULL) == root, true);
    CHECK_EQ(ramfs_lookup(&fs, notes, "/../../docs//notes/.", NULL) == notes, true);

    /* Files: create, write, append, replace. */
    struct ramfs_node *file;
    CHECK_EQ(ramfs_create(&fs, notes, "../readme", &file), RAMFS_OK);
    check_path(file, "/docs/readme");
    CHECK_EQ(file->size, 0);
    CHECK_EQ(ramfs_write(&fs, file, "hello", 5, false), RAMFS_OK);
    CHECK_EQ(ramfs_write(&fs, file, " world", 6, true), RAMFS_OK);
    CHECK_EQ(file->size, 11);
    CHECK_EQ(memcmp(file->data, "hello world", 11), 0);
    CHECK_EQ(fs.data_bytes, 11);
    struct ramfs_node *same;
    CHECK_EQ(ramfs_create(&fs, root, "docs/readme", &same), RAMFS_OK);
    CHECK_EQ(same == file, true); /* existing file kept */
    CHECK_EQ(ramfs_create(&fs, root, "docs", &same), RAMFS_IS_DIRECTORY);
    CHECK_EQ(ramfs_write(&fs, file, "x", 1, false), RAMFS_OK);
    CHECK_EQ(fs.data_bytes, 1);
    CHECK_EQ(ramfs_write(&fs, file, NULL, 0, false), RAMFS_OK);
    CHECK_EQ(file->size, 0);
    CHECK_EQ(file->data == NULL, true);
    CHECK_EQ(ramfs_write(&fs, docs, "x", 1, false), RAMFS_IS_DIRECTORY);
    CHECK_EQ(ramfs_write(&fs, file, "x", RAMFS_FILE_MAX + 1, false), RAMFS_TOO_BIG);

    enum ramfs_error error;
    CHECK_EQ(ramfs_lookup(&fs, root, "docs/readme/x", &error) == NULL, true);
    CHECK_EQ(error, RAMFS_NOT_DIRECTORY);
    CHECK_EQ(ramfs_lookup(&fs, root, "nope", &error) == NULL, true);
    CHECK_EQ(error, RAMFS_NOT_FOUND);

    /* Entries are sorted by name. */
    CHECK_EQ(ramfs_mkdir(&fs, docs, "b"), RAMFS_OK);
    CHECK_EQ(ramfs_mkdir(&fs, docs, "a"), RAMFS_OK);
    CHECK_EQ(ramfs_mkdir(&fs, docs, "zz"), RAMFS_OK);
    const char *order[] = {"a", "b", "notes", "readme", "zz"};
    size_t i = 0;
    for (struct ramfs_node *c = docs->first_child; c != NULL; c = c->next_sibling, i++) {
        CHECK_EQ(i < 5 && strcmp(c->name, order[i]) == 0, true);
    }
    CHECK_EQ(i, 5);

    /* Removing. */
    CHECK_EQ(ramfs_remove(&fs, root, "docs", root), RAMFS_NOT_EMPTY);
    CHECK_EQ(ramfs_remove(&fs, root, "/", root), RAMFS_BUSY);
    CHECK_EQ(ramfs_remove(&fs, root, "docs/notes", notes), RAMFS_BUSY); /* current */
    CHECK_EQ(ramfs_remove(&fs, root, "docs", notes), RAMFS_BUSY);       /* above it */
    CHECK_EQ(ramfs_remove(&fs, root, "docs/zz/q", root), RAMFS_NOT_FOUND);
    CHECK_EQ(ramfs_remove(&fs, root, "docs/b", root), RAMFS_OK);
    CHECK_EQ(ramfs_lookup(&fs, root, "docs/b", NULL) == NULL, true);
    CHECK_EQ(ramfs_write(&fs, file, "data", 4, false), RAMFS_OK);
    CHECK_EQ(ramfs_remove(&fs, docs, "readme", root), RAMFS_OK);
    CHECK_EQ(fs.data_bytes, 0);
    const size_t nodes = fs.node_count;
    CHECK_EQ(nodes, 6); /* root, docs, notes, the long name, a, zz */
    ramfs_destroy(&fs);
    CHECK_EQ(fs.node_count, 0);
}

static void test_paths(void)
{
    struct ramfs fs;
    CHECK_EQ(ramfs_init(&fs, test_alloc, free), RAMFS_OK);
    CHECK_EQ(ramfs_mkdir(&fs, fs.root, "abc"), RAMFS_OK);
    struct ramfs_node *abc = ramfs_lookup(&fs, fs.root, "abc", NULL);
    char small[4];
    CHECK_EQ(ramfs_path(abc, small, sizeof small), 4);
    CHECK_EQ(strcmp(small, "/ab"), 0); /* truncated, terminated */
    CHECK_EQ(ramfs_path(fs.root, NULL, 0), 1);
    char one[1];
    CHECK_EQ(ramfs_path(abc, one, sizeof one), 4);
    CHECK_EQ(one[0], '\0');
    CHECK_EQ(ramfs_path(fs.root, small, sizeof small), 1);
    CHECK_EQ(strcmp(small, "/"), 0);
    CHECK_EQ(ramfs_mkdir(&fs, abc, "."), RAMFS_EXISTS);

    /* A path longer than any fixed buffer keeps its start when truncated. */
    struct ramfs_node *deep = fs.root;
    for (int level = 0; level < 60; level++) {
        CHECK_EQ(ramfs_mkdir(&fs, deep, "abcdefghijklmnopqrstuvwxyz"), RAMFS_OK);
        deep = ramfs_lookup(&fs, deep, "abcdefghijklmnopqrstuvwxyz", NULL);
    }
    char head[8];
    CHECK_EQ(ramfs_path(deep, head, sizeof head), 60u * 27u);
    CHECK_EQ(strcmp(head, "/abcdef"), 0);
    CHECK_EQ(strcmp(ramfs_error_name(RAMFS_NOT_FOUND), "no such file or directory"), 0);
    ramfs_destroy(&fs);
}

static void test_out_of_memory(void)
{
    /* Every allocation failing in turn: an error, and nothing leaked or
     * half-made (leak checking and the node count would show it). */
    for (long fail_at = 0; fail_at < 6; fail_at++) {
        struct ramfs fs;
        allowed = -1;
        CHECK_EQ(ramfs_init(&fs, test_alloc, free), RAMFS_OK);
        struct ramfs_node *file;
        CHECK_EQ(ramfs_create(&fs, fs.root, "f", &file), RAMFS_OK);
        CHECK_EQ(ramfs_write(&fs, file, "abc", 3, false), RAMFS_OK);
        allowed = fail_at;
        enum ramfs_error e1 = ramfs_mkdir(&fs, fs.root, "d");
        enum ramfs_error e2 = ramfs_write(&fs, file, "defg", 4, true);
        CHECK_EQ(e1 == RAMFS_OK || e1 == RAMFS_NO_MEMORY, true);
        CHECK_EQ(e2 == RAMFS_OK || e2 == RAMFS_NO_MEMORY, true);
        CHECK_EQ(file->size, e2 == RAMFS_OK ? 7u : 3u); /* old data kept on failure */
        CHECK_EQ(memcmp(file->data, "abc", 3), 0);
        CHECK_EQ(fs.node_count, e1 == RAMFS_OK ? 3u : 2u);
        allowed = -1;
        ramfs_destroy(&fs);
    }
    allowed = 0;
    struct ramfs fs;
    CHECK_EQ(ramfs_init(&fs, test_alloc, free), RAMFS_NO_MEMORY);
    allowed = -1;
}

/* Appends in small pieces: few allocations (the room doubles), the bytes
 * all there in order, and a whole write afterwards takes its exact size. */
static void test_appends(void)
{
    struct ramfs fs;
    CHECK_EQ(ramfs_init(&fs, test_alloc, free), RAMFS_OK);
    struct ramfs_node *file;
    CHECK_EQ(ramfs_create(&fs, fs.root, "log", &file), RAMFS_OK);
    alloc_calls = 0;
    for (int i = 0; i < 10000; i++) {
        const char c = (char)('a' + i % 26);
        CHECK_EQ(ramfs_write(&fs, file, &c, 1, true), RAMFS_OK);
    }
    CHECK_EQ(file->size, 10000u);
    CHECK_EQ(fs.data_bytes, 10000u);
    CHECK_EQ(alloc_calls <= 16, true); /* 1, 2, 4, ... 16384 */
    int in_order = 1;
    for (int i = 0; i < 10000; i++) {
        in_order &= file->data[i] == (uint8_t)('a' + i % 26);
    }
    CHECK_EQ(in_order, 1);
    CHECK_EQ(ramfs_write(&fs, file, "xyz", 3, false), RAMFS_OK);
    CHECK_EQ(file->size, 3u);
    CHECK_EQ(file->capacity, 3u);
    CHECK_EQ(fs.data_bytes, 3u);
    /* Up to the limit, not past it. */
    static uint8_t big[RAMFS_FILE_MAX];
    CHECK_EQ(ramfs_write(&fs, file, big, RAMFS_FILE_MAX - 3, true), RAMFS_OK);
    CHECK_EQ(file->size, (size_t)RAMFS_FILE_MAX);
    CHECK_EQ(ramfs_write(&fs, file, "x", 1, true), RAMFS_TOO_BIG);
    ramfs_destroy(&fs);
}

/* Writes at an offset: over the middle, past the end over zeros, a
 * file grown a block at a time in few allocations, and the limit. */
static void test_write_at(void)
{
    struct ramfs fs;
    CHECK_EQ(ramfs_init(&fs, test_alloc, free), RAMFS_OK);
    struct ramfs_node *file, *dir;
    CHECK_EQ(ramfs_create(&fs, fs.root, "f", &file), RAMFS_OK);
    CHECK_EQ(ramfs_write(&fs, file, "abcdef", 6, false), RAMFS_OK);
    CHECK_EQ(ramfs_write_at(&fs, file, 2, "XY", 2), RAMFS_OK);
    CHECK_EQ(file->size, 6u);
    CHECK_EQ(memcmp(file->data, "abXYef", 6), 0);
    CHECK_EQ(ramfs_write_at(&fs, file, 9, "Z", 1), RAMFS_OK);
    CHECK_EQ(file->size, 10u);
    CHECK_EQ(memcmp(file->data, "abXYef\0\0\0Z", 10), 0);
    CHECK_EQ(fs.data_bytes, 10u);
    CHECK_EQ(ramfs_write_at(&fs, file, 10, "", 0), RAMFS_OK); /* nothing, at the end */
    CHECK_EQ(file->size, 10u);

    /* 512 blocks of 512 bytes, each written at the end. */
    CHECK_EQ(ramfs_write(&fs, file, "", 0, false), RAMFS_OK);
    alloc_calls = 0;
    uint8_t block[512];
    for (size_t i = 0; i < 512; i++) {
        memset(block, (int)(i & 0xff), sizeof block);
        CHECK_EQ(ramfs_write_at(&fs, file, i * sizeof block, block, sizeof block), RAMFS_OK);
    }
    CHECK_EQ(file->size, 512u * 512u);
    CHECK_EQ(alloc_calls <= 12, true);
    int same = 1;
    for (size_t i = 0; i < 512u * 512u; i++) {
        same &= file->data[i] == (uint8_t)((i / 512) & 0xff);
    }
    CHECK_EQ(same, 1);

    CHECK_EQ(ramfs_write_at(&fs, file, RAMFS_FILE_MAX, "x", 1), RAMFS_TOO_BIG);
    CHECK_EQ(ramfs_write_at(&fs, file, RAMFS_FILE_MAX - 1, "x", 1), RAMFS_OK);
    CHECK_EQ(file->size, (size_t)RAMFS_FILE_MAX);
    CHECK_EQ(file->data[512u * 512u], 0); /* the hole before it */
    CHECK_EQ(ramfs_mkdir(&fs, fs.root, "d"), RAMFS_OK);
    enum ramfs_error e;
    dir = ramfs_lookup(&fs, fs.root, "d", &e);
    CHECK_EQ(ramfs_write_at(&fs, dir, 0, "x", 1), RAMFS_IS_DIRECTORY);
    ramfs_destroy(&fs);
}

/* A removed file that is held keeps its data, apart from a new one of the
 * same name, until it was released as often as it was held. */
static void test_held(void)
{
    struct ramfs fs;
    CHECK_EQ(ramfs_init(&fs, test_alloc, free), RAMFS_OK);
    struct ramfs_node *old, *new;
    CHECK_EQ(ramfs_create(&fs, fs.root, "f", &old), RAMFS_OK);
    CHECK_EQ(ramfs_write(&fs, old, "old", 3, false), RAMFS_OK);
    ramfs_hold(old);
    ramfs_hold(old);
    CHECK_EQ(ramfs_remove(&fs, fs.root, "f", fs.root), RAMFS_OK);
    CHECK_EQ(ramfs_lookup(&fs, fs.root, "f", NULL) == NULL, true);
    CHECK_EQ(ramfs_create(&fs, fs.root, "f", &new), RAMFS_OK);
    CHECK_EQ(new != old, true);
    CHECK_EQ(ramfs_write(&fs, old, "er", 2, true), RAMFS_OK);
    CHECK_EQ(new->size, 0u);
    CHECK_EQ(fs.node_count, 3u);
    CHECK_EQ(fs.data_bytes, 5u);
    ramfs_release(&fs, old);
    CHECK_EQ(memcmp(old->data, "older", 5), 0);
    ramfs_release(&fs, old);
    CHECK_EQ(fs.node_count, 2u);
    CHECK_EQ(fs.data_bytes, 0u);
    CHECK_EQ(fs.removed == NULL, true);
    /* Held but never removed: releasing it leaves it there. */
    ramfs_hold(new);
    ramfs_release(&fs, new);
    CHECK_EQ(ramfs_lookup(&fs, fs.root, "f", NULL) == new, true);
    /* Still held when everything goes. */
    ramfs_hold(new);
    CHECK_EQ(ramfs_remove(&fs, fs.root, "f", fs.root), RAMFS_OK);
    ramfs_destroy(&fs);
    CHECK_EQ(fs.node_count, 0u);
}

int main(void)
{
    test_held();
    test_appends();
    test_write_at();
    test_tree();
    test_paths();
    test_out_of_memory();
    UNIT_TEST_MAIN_END("ramfs");
}
