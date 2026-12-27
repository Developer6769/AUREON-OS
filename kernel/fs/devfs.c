/*
 * kernel/fs/devfs.c - /dev: files that are devices.
 */
#include "kernel/fs/devfs.h"

#include "kernel/random.h"
#include "kernel/ui/console.h"
#include "lib/string.h"
#include "mm/kheap.h"

#include <stdint.h>

static const char *const names[] = {"null", "zero", "random", "console"};
#define DEVICES (sizeof names / sizeof names[0])

size_t devfs_count(void)
{
    return DEVICES;
}

const char *devfs_name(size_t i)
{
    return i < DEVICES ? names[i] : NULL;
}

static int find(const char *name)
{
    for (size_t i = 0; i < DEVICES; i++) {
        if (strcmp(name, names[i]) == 0) {
            return (int)i;
        }
    }
    return -1;
}

bool devfs_exists(const char *name)
{
    return find(name) >= 0;
}

bool devfs_read(const char *name, char **data, size_t *size)
{
    static const size_t sizes[] = {0, 512, 64, 0};
    const int device = find(name);
    if (device < 0) {
        return false;
    }
    *size = sizes[device];
    *data = kmalloc(*size + 1);
    if (*data == NULL) {
        return false;
    }
    memset(*data, 0, *size + 1);
    if (device == 2) {
        random_bytes(*data, *size);
    }
    return true;
}

bool devfs_write(const char *name, const void *data, size_t size)
{
    const int device = find(name);
    if (device < 0) {
        return false;
    }
    if (device == 3) {
        const char *text = data;
        for (size_t i = 0; i < size; i++) {
            console_putc(text[i]);
        }
    }
    return true;
}
