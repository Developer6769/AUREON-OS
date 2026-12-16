/*
 * kernel/syscall.c - System calls. See syscall.h.
 */
#include "kernel/syscall.h"

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/paging.h"
#include "drivers/input/keyboard.h"
#include "drivers/timer/pit.h"
#include "kernel/console.h"
#include "kernel/sched.h"
#include "mm/vmm.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Whether [address, address + length) is in user pages of the running
 * program, writable too if `write`. */
static bool user_range(uint64_t address, uint64_t length, bool write)
{
    const uint64_t space = sched_current_space();
    if (space == 0 || address >= VMM_USER_END || length > VMM_USER_END - address) {
        return false;
    }
    if (length == 0) {
        return true;
    }
    const uint64_t last = (address + length - 1) & ~(uint64_t)(PAGING_PAGE_SIZE - 1);
    for (uint64_t page = address & ~(uint64_t)(PAGING_PAGE_SIZE - 1); page <= last;
         page += PAGING_PAGE_SIZE) {
        uint64_t physical, flags;
        if (!vmm_space_translate(space, page, &physical, &flags) || (flags & PTE_USER) == 0 ||
            (write && (flags & PTE_WRITABLE) == 0)) {
            return false;
        }
    }
    return true;
}

static int64_t sys_write(uint64_t buffer, uint64_t length)
{
    if (!user_range(buffer, length, false)) {
        return SYSCALL_ERROR_BAD_ADDRESS;
    }
    /* The program's pages are mapped in the loaded address space. */
    const char *text = (const char *)(uintptr_t)buffer;
    char chunk[129];
    for (uint64_t done = 0; done < length;) {
        size_t n = 0;
        while (n < sizeof chunk - 1 && done < length) {
            const char c = text[done++];
            if (c != '\0') {
                chunk[n++] = c;
            }
        }
        chunk[n] = '\0';
        console_write(chunk);
    }
    return (int64_t)length;
}

static int64_t sys_read_key(void)
{
    for (;;) {
        char c;
        cpu_disable_interrupts();
        if (keyboard_read_char(&c)) {
            return (uint8_t)c;
        }
        sched_sleep(1);
    }
}

static uint64_t milliseconds(void)
{
    return pit_ticks() * (pit_tick_length_ns() / 1000u) / 1000u;
}

void syscall_dispatch(struct interrupt_frame *frame)
{
    int64_t result = 0;
    if ((frame->cs & 3) != 3) {
        frame->rax = (uint64_t)SYSCALL_ERROR_BAD_CALL; /* only from user mode */
        return;
    }
    switch (frame->rax) {
    case SYS_EXIT:
        sched_exit();
    case SYS_WRITE:
        result = sys_write(frame->rdi, frame->rsi);
        break;
    case SYS_READ_KEY:
        result = sys_read_key();
        break;
    case SYS_SLEEP: {
        const uint64_t tick_ms = pit_tick_length_ns() / 1000000u;
        sched_sleep(tick_ms == 0 ? frame->rdi : (frame->rdi + tick_ms - 1) / tick_ms);
        break;
    }
    case SYS_TIME:
        result = (int64_t)milliseconds();
        break;
    case SYS_GETPID:
        result = sched_current_id();
        break;
    case SYS_YIELD:
        sched_yield();
        break;
    default:
        result = SYSCALL_ERROR_BAD_CALL;
        break;
    }
    frame->rax = (uint64_t)result;
}
