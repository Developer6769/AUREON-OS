/*
 * lib/fs/ramfs.h - A filesystem in memory: directories and files.
 *
 * A tree of nodes from a root directory. Paths are absolute ("/a/b") or
 * relative to a given directory ("b", "../c"); empty components are skipped,
 * "." is the directory itself and ".." its parent (the root's is the root).
 * Names are 1 to RAMFS_NAME_MAX printable characters other than '/', and
 * not "." or "..". A directory lists its entries sorted by name.
 *
 * Everything is lost when the machine stops: there is no disk behind it.
 * Memory comes from the allocator given to ramfs_init(), so the same code
 * runs in the kernel (on the kernel heap) and in the host-side unit tests
 * (tests/unit/test_ramfs.c, on malloc).
 */
#ifndef AUREON_LIB_RAMFS_H
#define AUREON_LIB_RAMFS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define RAMFS_NAME_MAX 31
#define RAMFS_FILE_MAX (1024u * 1024u) /* bytes in one file */

enum ramfs_type {
    RAMFS_FILE,
    RAMFS_DIRECTORY,
};

enum ramfs_error {
    RAMFS_OK = 0,
    RAMFS_NOT_FOUND,     /* no such file or directory */
    RAMFS_EXISTS,        /* already exists */
    RAMFS_NOT_DIRECTORY, /* a path component, or the target, is a file */
    RAMFS_IS_DIRECTORY,  /* a file was needed */
    RAMFS_NOT_EMPTY,     /* a directory with entries */
    RAMFS_BAD_NAME,      /* not a valid name, or no name at all */
    RAMFS_NO_MEMORY,     /* the allocator failed */
    RAMFS_TOO_BIG,       /* over RAMFS_FILE_MAX */
    RAMFS_BUSY,          /* the root, or the current directory or one above it */
};

struct ramfs_node {
    char name[RAMFS_NAME_MAX + 1]; /* "" for the root */
    enum ramfs_type type;
    struct ramfs_node *parent;      /* the root's is itself */
    struct ramfs_node *first_child; /* directories: entries sorted by name */
    struct ramfs_node *next_sibling;
    uint8_t *data; /* files: size bytes, NULL when empty */
    size_t size;
    uint32_t uid;    /* the owner; 0, and 0755 or 0644, unless the caller */
    uint16_t mode;   /* sets others: kept here, checked by kernel/fs/vfs.c */
    size_t capacity; /* bytes allocated at data: appends grow it by doubling */
    uint32_t held;   /* ramfs_hold() calls not yet undone */
};

struct ramfs {
    struct ramfs_node *root;
    void *(*alloc)(size_t size);
    void (*free)(void *pointer);
    size_t node_count; /* the root included */
    size_t data_bytes; /* in all files */
    /* Removed but still held, by next_sibling; their parent is NULL. */
    struct ramfs_node *removed;
};

/* Set up an empty filesystem: just the root directory. */
enum ramfs_error ramfs_init(struct ramfs *fs, void *(*alloc)(size_t), void (*free)(void *));

/* Free every node and all file data. */
void ramfs_destroy(struct ramfs *fs);

/* The node at `path`, from directory `from` for a relative path. NULL if
 * there is none, with the reason in *error (if error is not NULL). */
struct ramfs_node *ramfs_lookup(const struct ramfs *fs, const struct ramfs_node *from,
                                const char *path, enum ramfs_error *error);

/* Make a directory. Its parent must exist. */
enum ramfs_error ramfs_mkdir(struct ramfs *fs, struct ramfs_node *from, const char *path);

/* The file at `path`, made empty if it does not exist (its directory must).
 * An existing directory there is RAMFS_IS_DIRECTORY. */
enum ramfs_error ramfs_create(struct ramfs *fs, struct ramfs_node *from, const char *path,
                              struct ramfs_node **file);

/* Replace a file's contents with `size` bytes, or add them at its end. */
enum ramfs_error ramfs_write(struct ramfs *fs, struct ramfs_node *file, const void *data,
                             size_t size, bool append);

/* Write `size` bytes at `offset`, over what is there; a file shorter than
 * `offset` is first filled with zeros up to it. */
enum ramfs_error ramfs_write_at(struct ramfs *fs, struct ramfs_node *file, size_t offset,
                                const void *data, size_t size);

/*
 * Remove a file, or an empty directory. `current` is the caller's current
 * directory: it and the directories above it cannot be removed, nor can
 * the root.
 */
enum ramfs_error ramfs_remove(struct ramfs *fs, const struct ramfs_node *from, const char *path,
                              const struct ramfs_node *current);

/* Keep `node` while it is open: if it is removed, only its name goes, and
 * the node with its data once ramfs_release() was called as often. */
void ramfs_hold(struct ramfs_node *node);
void ramfs_release(struct ramfs *fs, struct ramfs_node *node);

/* The node's absolute path ("/" for the root) in `out`, truncated to fit
 * `size` bytes, NUL included. Returns its full length. */
size_t ramfs_path(const struct ramfs_node *node, char *out, size_t size);

/* A short description of an error, such as "no such file or directory". */
const char *ramfs_error_name(enum ramfs_error error);

#endif /* AUREON_LIB_RAMFS_H */
