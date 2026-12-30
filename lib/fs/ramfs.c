/*
 * lib/fs/ramfs.c - A filesystem in memory. See ramfs.h.
 */
#include "lib/fs/ramfs.h"

#include "lib/string.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

static size_t text_length(const char *s)
{
    size_t n = 0;
    while (s[n] != '\0') {
        n++;
    }
    return n;
}

/* Compare a NUL-terminated name with `length` bytes of a path component. */
static int compare_name(const char *name, const char *component, size_t length)
{
    for (size_t i = 0; i < length; i++) {
        if (name[i] != component[i]) {
            return (unsigned char)name[i] - (unsigned char)component[i];
        }
        if (name[i] == '\0') {
            return -1;
        }
    }
    return name[length] == '\0' ? 0 : 1;
}

static void copy_bytes(void *to, const void *from, size_t size)
{
    memcpy(to, from, size);
}

static struct ramfs_node *new_node(struct ramfs *fs, enum ramfs_type type)
{
    struct ramfs_node *node = fs->alloc(sizeof *node);
    if (node == NULL) {
        return NULL;
    }
    *node = (struct ramfs_node){.type = type, .mode = type == RAMFS_DIRECTORY ? 0755 : 0644};
    fs->node_count++;
    return node;
}

enum ramfs_error ramfs_init(struct ramfs *fs, void *(*alloc)(size_t), void (*free)(void *))
{
    *fs = (struct ramfs){.alloc = alloc, .free = free};
    fs->root = new_node(fs, RAMFS_DIRECTORY);
    if (fs->root == NULL) {
        return RAMFS_NO_MEMORY;
    }
    fs->root->parent = fs->root;
    return RAMFS_OK;
}

static void free_tree(struct ramfs *fs, struct ramfs_node *node)
{
    struct ramfs_node *child = node->first_child;
    while (child != NULL) {
        struct ramfs_node *next = child->next_sibling;
        free_tree(fs, child);
        child = next;
    }
    if (node->data != NULL) {
        fs->free(node->data);
        fs->data_bytes -= node->size;
    }
    fs->free(node);
    fs->node_count--;
}

void ramfs_destroy(struct ramfs *fs)
{
    if (fs->root != NULL) {
        free_tree(fs, fs->root);
        fs->root = NULL;
    }
    while (fs->removed != NULL) {
        struct ramfs_node *node = fs->removed;
        fs->removed = node->next_sibling;
        free_tree(fs, node);
    }
}

static struct ramfs_node *find_child(const struct ramfs_node *directory, const char *component,
                                     size_t length)
{
    for (struct ramfs_node *child = directory->first_child; child != NULL;
         child = child->next_sibling) {
        if (compare_name(child->name, component, length) == 0) {
            return child;
        }
    }
    return NULL;
}

/*
 * Walk `length` bytes of `path` from `from` (or the root, if absolute).
 * Returns the node reached, or NULL with *error set.
 */
static struct ramfs_node *walk(const struct ramfs *fs, const struct ramfs_node *from,
                               const char *path, size_t length, enum ramfs_error *error)
{
    struct ramfs_node *node = (struct ramfs_node *)from;
    size_t i = 0;
    if (length > 0 && path[0] == '/') {
        node = fs->root;
    }
    while (i < length) {
        while (i < length && path[i] == '/') {
            i++;
        }
        const size_t start = i;
        while (i < length && path[i] != '/') {
            i++;
        }
        const size_t component = i - start;
        if (component == 0) {
            break;
        }
        if (node->type != RAMFS_DIRECTORY) {
            *error = RAMFS_NOT_DIRECTORY;
            return NULL;
        }
        if (component == 1 && path[start] == '.') {
            continue;
        }
        if (component == 2 && path[start] == '.' && path[start + 1] == '.') {
            node = node->parent;
            continue;
        }
        node = find_child(node, path + start, component);
        if (node == NULL) {
            *error = RAMFS_NOT_FOUND;
            return NULL;
        }
    }
    return node;
}

struct ramfs_node *ramfs_lookup(const struct ramfs *fs, const struct ramfs_node *from,
                                const char *path, enum ramfs_error *error)
{
    enum ramfs_error ignored;
    if (error == NULL) {
        error = &ignored;
    }
    *error = RAMFS_OK;
    if (path == NULL) {
        *error = RAMFS_NOT_FOUND;
        return NULL;
    }
    return walk(fs, from, path, text_length(path), error);
}

/* Split `path` into its directory part and last component. */
struct split {
    size_t directory_length; /* bytes of path naming the directory */
    const char *name;
    size_t name_length;
};

static struct split split_path(const char *path)
{
    size_t end = text_length(path);
    while (end > 0 && path[end - 1] == '/') {
        end--;
    }
    size_t start = end;
    while (start > 0 && path[start - 1] != '/') {
        start--;
    }
    return (struct split){start, path + start, end - start};
}

static bool valid_name(const char *name, size_t length)
{
    if (length == 0 || length > RAMFS_NAME_MAX) {
        return false;
    }
    if ((length == 1 && name[0] == '.') || (length == 2 && name[0] == '.' && name[1] == '.')) {
        return false;
    }
    for (size_t i = 0; i < length; i++) {
        if (name[i] < ' ' || name[i] > '~' || name[i] == '/') {
            return false;
        }
    }
    return true;
}

/* Link `node` into `directory`, keeping the entries sorted by name. */
static void insert_sorted(struct ramfs_node *directory, struct ramfs_node *node)
{
    struct ramfs_node **link = &directory->first_child;
    while (*link != NULL && compare_name((*link)->name, node->name, text_length(node->name)) < 0) {
        link = &(*link)->next_sibling;
    }
    node->next_sibling = *link;
    *link = node;
    node->parent = directory;
}

/* Make a new entry of `type` at `path`; *existing gets a node already there. */
static enum ramfs_error make_entry(struct ramfs *fs, struct ramfs_node *from, const char *path,
                                   enum ramfs_type type, struct ramfs_node **made,
                                   struct ramfs_node **existing)
{
    *made = NULL;
    *existing = NULL;
    if (path == NULL) {
        return RAMFS_BAD_NAME;
    }
    const struct split split = split_path(path);
    enum ramfs_error error = RAMFS_OK;
    struct ramfs_node *directory = walk(fs, from, path, split.directory_length, &error);
    if (directory == NULL) {
        return error;
    }
    if (directory->type != RAMFS_DIRECTORY) {
        return RAMFS_NOT_DIRECTORY;
    }
    struct ramfs_node *found = find_child(directory, split.name, split.name_length);
    if (found == NULL && split.name_length > 0 && split.name_length <= 2 && split.name[0] == '.' &&
        split.name[split.name_length - 1] == '.') {
        found = split.name_length == 1 ? directory : directory->parent; /* "." or ".." */
    }
    if (found != NULL) {
        *existing = found;
        return RAMFS_EXISTS;
    }
    if (!valid_name(split.name, split.name_length)) {
        return RAMFS_BAD_NAME;
    }
    struct ramfs_node *node = new_node(fs, type);
    if (node == NULL) {
        return RAMFS_NO_MEMORY;
    }
    copy_bytes(node->name, split.name, split.name_length);
    node->name[split.name_length] = '\0';
    insert_sorted(directory, node);
    *made = node;
    return RAMFS_OK;
}

enum ramfs_error ramfs_mkdir(struct ramfs *fs, struct ramfs_node *from, const char *path)
{
    struct ramfs_node *made, *existing;
    return make_entry(fs, from, path, RAMFS_DIRECTORY, &made, &existing);
}

enum ramfs_error ramfs_create(struct ramfs *fs, struct ramfs_node *from, const char *path,
                              struct ramfs_node **file)
{
    struct ramfs_node *made, *existing;
    *file = NULL;
    const enum ramfs_error error = make_entry(fs, from, path, RAMFS_FILE, &made, &existing);
    if (error == RAMFS_EXISTS) {
        if (existing->type != RAMFS_FILE) {
            return RAMFS_IS_DIRECTORY;
        }
        *file = existing;
        return RAMFS_OK;
    }
    *file = made;
    return error;
}

enum ramfs_error ramfs_write(struct ramfs *fs, struct ramfs_node *file, const void *data,
                             size_t size, bool append)
{
    if (file->type != RAMFS_FILE) {
        return RAMFS_IS_DIRECTORY;
    }
    const size_t keep = append ? file->size : 0;
    if (size > RAMFS_FILE_MAX || keep > RAMFS_FILE_MAX - size) {
        return RAMFS_TOO_BIG;
    }
    const size_t total = keep + size;
    if (append && total <= file->capacity) {
        /* Room left from an earlier append: no copy of what is there. */
        if (size > 0) {
            copy_bytes(file->data + keep, data, size);
        }
    } else {
        /* An append doubles the room, so a file written in small pieces
         * costs O(size) in all instead of O(size^2); a whole write gets
         * exactly its size. */
        size_t capacity = total;
        if (append && keep > capacity / 2) {
            capacity = keep > RAMFS_FILE_MAX / 2 ? RAMFS_FILE_MAX : 2 * keep;
        }
        uint8_t *bytes = NULL;
        if (capacity > 0) {
            bytes = fs->alloc(capacity);
            if (bytes == NULL) {
                return RAMFS_NO_MEMORY;
            }
            if (keep > 0) {
                copy_bytes(bytes, file->data, keep);
            }
            if (size > 0) {
                copy_bytes(bytes + keep, data, size);
            }
        }
        if (file->data != NULL) {
            fs->free(file->data);
        }
        file->data = bytes;
        file->capacity = capacity;
    }
    fs->data_bytes = fs->data_bytes - file->size + total;
    file->size = total;
    return RAMFS_OK;
}

enum ramfs_error ramfs_write_at(struct ramfs *fs, struct ramfs_node *file, size_t offset,
                                const void *data, size_t size)
{
    if (file->type != RAMFS_FILE) {
        return RAMFS_IS_DIRECTORY;
    }
    if (offset > RAMFS_FILE_MAX || size > RAMFS_FILE_MAX - offset) {
        return RAMFS_TOO_BIG;
    }
    const size_t end = offset + size;
    const size_t total = end > file->size ? end : file->size;
    if (total > file->capacity) {
        /* Doubled, as for appends, so growing a file in steps stays O(size). */
        size_t capacity = total;
        if (file->size > capacity / 2) {
            capacity = file->size > RAMFS_FILE_MAX / 2 ? RAMFS_FILE_MAX : 2 * file->size;
        }
        uint8_t *bytes = fs->alloc(capacity);
        if (bytes == NULL) {
            return RAMFS_NO_MEMORY;
        }
        if (file->size > 0) {
            copy_bytes(bytes, file->data, file->size);
        }
        if (file->data != NULL) {
            fs->free(file->data);
        }
        file->data = bytes;
        file->capacity = capacity;
    }
    if (offset > file->size) {
        memset(file->data + file->size, 0, offset - file->size); /* the hole */
    }
    if (size > 0) {
        copy_bytes(file->data + offset, data, size);
    }
    fs->data_bytes = fs->data_bytes - file->size + total;
    file->size = total;
    return RAMFS_OK;
}

enum ramfs_error ramfs_remove(struct ramfs *fs, const struct ramfs_node *from, const char *path,
                              const struct ramfs_node *current)
{
    enum ramfs_error error;
    struct ramfs_node *node = ramfs_lookup(fs, from, path, &error);
    if (node == NULL) {
        return error;
    }
    if (node == fs->root) {
        return RAMFS_BUSY;
    }
    for (const struct ramfs_node *up = current; up != NULL; up = up->parent) {
        if (up == node) {
            return RAMFS_BUSY;
        }
        if (up == fs->root) {
            break;
        }
    }
    if (node->type == RAMFS_DIRECTORY && node->first_child != NULL) {
        return RAMFS_NOT_EMPTY;
    }
    struct ramfs_node **link = &node->parent->first_child;
    while (*link != node) {
        link = &(*link)->next_sibling;
    }
    *link = node->next_sibling;
    node->next_sibling = NULL;
    if (node->held > 0) {
        node->parent = NULL;
        node->next_sibling = fs->removed;
        fs->removed = node;
    } else {
        free_tree(fs, node);
    }
    return RAMFS_OK;
}

void ramfs_hold(struct ramfs_node *node)
{
    node->held++;
}

void ramfs_release(struct ramfs *fs, struct ramfs_node *node)
{
    if (--node->held > 0 || node->parent != NULL) {
        return;
    }
    struct ramfs_node **link = &fs->removed;
    while (*link != node) {
        link = &(*link)->next_sibling;
    }
    *link = node->next_sibling;
    free_tree(fs, node);
}

size_t ramfs_path(const struct ramfs_node *node, char *out, size_t size)
{
    /* Measure first: the names from the root down, each after a '/'. */
    size_t length = 0;
    for (const struct ramfs_node *n = node; n->parent != n; n = n->parent) {
        length += 1 + text_length(n->name);
    }
    if (out == NULL || size == 0) {
        return length == 0 ? 1 : length;
    }
    const size_t limit = size - 1; /* bytes of path that fit */
    out[length < limit ? length : limit] = '\0';
    if (length == 0) {
        if (limit > 0) {
            out[0] = '/';
        }
        out[limit > 0 ? 1 : 0] = '\0';
        return 1;
    }
    /* Fill from the end: each name, then its '/', keeping what fits. */
    size_t end = length;
    for (const struct ramfs_node *n = node; n->parent != n; n = n->parent) {
        const size_t name_length = text_length(n->name);
        for (size_t i = 0; i < name_length; i++) {
            const size_t at = end - name_length + i;
            if (at < limit) {
                out[at] = n->name[i];
            }
        }
        end -= name_length + 1;
        if (end < limit) {
            out[end] = '/';
        }
    }
    return length;
}

const char *ramfs_error_name(enum ramfs_error error)
{
    switch (error) {
    case RAMFS_OK:
        return "no error";
    case RAMFS_NOT_FOUND:
        return "no such file or directory";
    case RAMFS_EXISTS:
        return "already exists";
    case RAMFS_NOT_DIRECTORY:
        return "not a directory";
    case RAMFS_IS_DIRECTORY:
        return "is a directory";
    case RAMFS_NOT_EMPTY:
        return "directory not empty";
    case RAMFS_BAD_NAME:
        return "invalid name";
    case RAMFS_NO_MEMORY:
        return "out of memory";
    case RAMFS_TOO_BIG:
        return "file too large";
    case RAMFS_BUSY:
        return "in use";
    }
    return "unknown error";
}
