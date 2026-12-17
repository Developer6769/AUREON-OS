/*
 * kernel/usercopy.h - Reading and writing the running program's memory.
 *
 * System calls get addresses from user mode. Every access to the memory
 * behind them goes through these functions, which check first that the
 * whole range is in the program's user pages (writable too, for a write),
 * so that a program cannot make the kernel read or write kernel memory, or
 * fault on an unmapped page. Each program has one thread, so nothing can
 * unmap the pages between the check and the copy.
 */
#ifndef AUREON_KERNEL_USERCOPY_H
#define AUREON_KERNEL_USERCOPY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Whether [address, address + length) is in user pages of the running
 * program, writable too if `write`. False if no program is running. */
bool user_range(uint64_t address, uint64_t length, bool write);

/* Copy `length` bytes from the program's `from` to the kernel's `to`.
 * False, having copied nothing, if the range is not readable. */
bool copy_from_user(void *to, uint64_t from, size_t length);

/* Copy `length` bytes from the kernel's `from` to the program's `to`.
 * False, having copied nothing, if the range is not writable. */
bool copy_to_user(uint64_t to, const void *from, size_t length);

/* Copy the NUL-terminated string at the program's `from` into `to`, which
 * holds `size` bytes, NUL included. False if it is unreadable or longer. */
bool copy_string_from_user(char *to, uint64_t from, size_t size);

#endif /* AUREON_KERNEL_USERCOPY_H */
