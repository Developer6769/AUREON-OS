/*
 * kernel/process.h - User programs: ELF executables run in ring 3.
 *
 * A process is a thread (kernel/sched.h) with its own address space: the
 * program's segments, mapped from 0x400000 or wherever its ELF file puts
 * them, and a 64 KiB stack below PROCESS_STACK_TOP, all in the user half;
 * the kernel half is mapped too, but only ring 0 can touch it. Code is
 * never writable, data never executable. The program starts at its entry
 * point with argc in RDI and argv in RSI, and talks to the kernel through
 * system calls (kernel/syscall.h). A fault in it ends the process with a
 * report, and the kernel goes on.
 */
#ifndef AUREON_KERNEL_PROCESS_H
#define AUREON_KERNEL_PROCESS_H

#include <stddef.h>
#include <stdint.h>

#define PROCESS_STACK_TOP   0x00007ffffffff000ull
#define PROCESS_STACK_PAGES 16
#define PROCESS_ARGS_MAX    3072 /* bytes of argument strings and pointers */

/*
 * Load the ELF executable in `data` (`size` bytes) into a new address space
 * and start it as thread `name`, with arguments argv[0 .. argc - 1].
 * Returns the thread id; on failure 0, with the reason in *error.
 */
uint32_t process_spawn(const char *name, const void *data, size_t size, size_t argc,
                       char *const argv[], const char **error);

/* Called for an exception in ring 3: report it and end the process. */
__attribute__((noreturn)) void process_fault(uint64_t vector, uint64_t rip, uint64_t address);

#endif /* AUREON_KERNEL_PROCESS_H */
