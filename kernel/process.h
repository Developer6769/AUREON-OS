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

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PROCESS_STACK_TOP   0x00007ffffffff000ull
#define PROCESS_STACK_PAGES 16
#define PROCESS_ARGS_MAX    3072 /* bytes of argument strings and pointers */
#define PROCESS_ARGC_MAX    31   /* arguments, argv[0] included */

/*
 * Load the ELF executable in `data` (`size` bytes) into a new address space
 * and start it as thread `name`, with arguments argv[0 .. argc - 1].
 * Returns the thread id; on failure 0, with the reason in *error.
 */
uint32_t process_spawn(const char *name, const void *data, size_t size, size_t argc,
                       char *const argv[], const char **error);

/* Exit statuses: exit()'s value, or one of these. */
#define PROCESS_STATUS_FAULT     139 /* ended by a CPU exception */
#define PROCESS_STATUS_INTERRUPT 130 /* stopped with Ctrl+C */
#define PROCESS_STATUS_KILLED    137 /* ended by kill */

/* Note how thread `id` ended (the last few are kept). */
void process_record_exit(uint32_t id, int status);

/* How thread `id` ended; false if it was not a program, is still
 * running, was killed, or ended too long ago to remember. */
bool process_exit_status(uint32_t id, int *status);

/* End the running process, which was asked to (by Ctrl+C or kill), with
 * the matching status. Called where it holds nothing: on its way back to
 * user mode. */
__attribute__((noreturn)) void process_end_requested(void);

/* Called for an exception in ring 3: report it and end the process. */
__attribute__((noreturn)) void process_fault(uint64_t vector, uint64_t rip, uint64_t address);

#endif /* AUREON_KERNEL_PROCESS_H */
