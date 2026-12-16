/*
 * kernel/syscall.h - The system calls user programs make with INT 0x80.
 *
 * The call number goes in RAX and up to three arguments in RDI, RSI and
 * RDX; the result comes back in RAX (negative on error). Every other
 * register is preserved. Pointers are checked: a buffer must lie in user
 * pages the program may access (writable, where the kernel writes it).
 * This is the whole interface; user/aureon.h wraps it for C programs.
 */
#ifndef AUREON_KERNEL_SYSCALL_H
#define AUREON_KERNEL_SYSCALL_H

#include "arch/x86_64/interrupt_frame.h"

#define SYS_EXIT     0 /* exit(status): end the program */
#define SYS_WRITE    1 /* write(buffer, length): print; returns length */
#define SYS_READ_KEY 2 /* read_key(): wait for a key; returns it */
#define SYS_SLEEP    3 /* sleep(milliseconds) */
#define SYS_TIME     4 /* time(): milliseconds since boot */
#define SYS_GETPID   5 /* getpid(): the thread id */
#define SYS_YIELD    6 /* yield(): let other threads run */

#define SYSCALL_ERROR_BAD_CALL    (-1)
#define SYSCALL_ERROR_BAD_ADDRESS (-2)

/* Handle the system call in `frame`, called from interrupt_dispatch(). */
void syscall_dispatch(struct interrupt_frame *frame);

#endif /* AUREON_KERNEL_SYSCALL_H */
