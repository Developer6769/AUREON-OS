/*
 * kernel/fs/boot_files.c - The files AUREON OS booted from. See boot_files.h.
 */
#include "kernel/fs/boot_files.h"

#include <limine.h>

static struct boot_file files[BOOT_FILES_MAX];
static size_t count;

static void add(const void *data, uint64_t size, const char *path)
{
    if (count == BOOT_FILES_MAX || data == NULL || path == NULL || path[0] == '\0') {
        return;
    }
    while (*path == '/') {
        path++;
    }
    struct boot_file *f = &files[count];
    size_t n = 0;
    for (; path[n] != '\0' && n + 1 < BOOT_FILE_PATH_MAX; n++) {
        f->path[n] = path[n];
    }
    f->path[n] = '\0';
    f->data = data;
    f->size = (size_t)size;
    count++;
}

void boot_files_capture(const struct limine_file *kernel,
                        const struct limine_module_response *modules)
{
    if (kernel != NULL) {
        add(kernel->address, kernel->size, "boot/aureon-kernel.elf");
    }
    if (modules != NULL) {
        for (uint64_t i = 0; i < modules->module_count; i++) {
            const struct limine_file *m = modules->modules[i];
            /* Each module's string is where it goes on a boot disk. */
            add(m->address, m->size, m->string);
        }
    }
}

size_t boot_files_count(void)
{
    return count;
}

const struct boot_file *boot_file_at(size_t index)
{
    return index < count ? &files[index] : NULL;
}
