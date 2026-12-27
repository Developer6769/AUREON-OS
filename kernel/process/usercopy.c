/*
 * kernel/process/usercopy.c - Reading and writing the running program's memory.
 * See usercopy.h.
 */
#include "kernel/process/usercopy.h"

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/paging.h"
#include "kernel/process/process.h"
#include "kernel/sched/sched.h"
#include "mm/vmm.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PAGE_MASK (~(uint64_t)(PAGING_PAGE_SIZE - 1))

bool usercopy_smap;

void usercopy_enable_smap(void)
{
    usercopy_smap = true;
}

static void open_user_access(void)
{
    if (usercopy_smap) {
        cpu_stac();
    }
}

static void close_user_access(void)
{
    if (usercopy_smap) {
        cpu_clac();
    }
}

bool user_range(uint64_t address, uint64_t length, bool write)
{
    const uint64_t space = sched_current_space();
    if (space == 0 || address >= VMM_USER_END || length > VMM_USER_END - address) {
        return false;
    }
    if (length == 0) {
        return true;
    }
    const uint64_t last = (address + length - 1) & PAGE_MASK;
    for (uint64_t page = address & PAGE_MASK; page <= last; page += PAGING_PAGE_SIZE) {
        uint64_t physical, flags;
        if (!vmm_space_translate(space, page, &physical, &flags)) {
            /* A page reserved with mmap and not yet touched: give it now. */
            if (!process_demand_page(page) ||
                !vmm_space_translate(space, page, &physical, &flags)) {
                return false;
            }
        }
        if ((flags & PTE_USER) == 0 || (write && (flags & PTE_WRITABLE) == 0)) {
            return false;
        }
    }
    return true;
}

bool copy_from_user(void *to, uint64_t from, size_t length)
{
    if (!user_range(from, length, false)) {
        return false;
    }
    /* The program's address space is the one loaded. */
    const volatile uint8_t *in = (const volatile uint8_t *)(uintptr_t)from;
    uint8_t *out = to;
    open_user_access();
    for (size_t i = 0; i < length; i++) {
        out[i] = in[i];
    }
    close_user_access();
    return true;
}

bool copy_to_user(uint64_t to, const void *from, size_t length)
{
    if (!user_range(to, length, true)) {
        return false;
    }
    volatile uint8_t *out = (volatile uint8_t *)(uintptr_t)to;
    const uint8_t *in = from;
    open_user_access();
    for (size_t i = 0; i < length; i++) {
        out[i] = in[i];
    }
    close_user_access();
    return true;
}

bool copy_string_from_user(char *to, uint64_t from, size_t size)
{
    for (size_t i = 0; i < size; i++) {
        const uint64_t at = from + i;
        /* Check each page once, as the string reaches it. */
        if ((i == 0 || (at & ~PAGE_MASK) == 0) && !user_range(at, 1, false)) {
            return false;
        }
        open_user_access();
        to[i] = *(const volatile char *)(uintptr_t)at;
        close_user_access();
        if (to[i] == '\0') {
            return true;
        }
    }
    return false; /* no NUL within `size` bytes */
}
