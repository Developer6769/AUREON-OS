/*
 * kernel/devfs.c - /dev: files that are devices.
 */
#include "kernel/devfs.h"

#include "arch/x86_64/cpu.h"
#include "kernel/console.h"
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

/* RDRAND's next value, or false if the CPU has none (or it failed). */
static bool rdrand(uint64_t *value)
{
    uint32_t eax, ebx, ecx, edx;
    __asm__ volatile("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(1), "c"(0));
    if ((ecx & (1u << 30)) == 0) {
        return false;
    }
    for (int tries = 0; tries < 10; tries++) {
        uint8_t ok;
        __asm__ volatile("rdrand %0; setc %1" : "=r"(*value), "=qm"(ok));
        if (ok) {
            return true;
        }
    }
    return false;
}

static uint64_t next_random(void)
{
    static uint64_t state;
    uint64_t value;
    if (rdrand(&value)) {
        return value;
    }
    /* xorshift64*, stirred with the time stamp counter. */
    state ^= cpu_read_tsc() | 1;
    state ^= state >> 12;
    state ^= state << 25;
    state ^= state >> 27;
    return state * 2685821657736338717ull;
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
        for (size_t i = 0; i < *size; i += 8) {
            const uint64_t r = next_random();
            memcpy(*data + i, &r, 8);
        }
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
