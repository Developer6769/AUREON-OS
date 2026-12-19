/*
 * kernel/panic.h - Unrecoverable error handling.
 *
 * panic() is the single exit path for errors the kernel cannot recover from.
 * It reports the reason on the console (serial, and in red on screen) and
 * stops the CPU. It never returns, so callers need no error path after it.
 * Callers with more detail to report (such as an exception's register dump)
 * print it first, then call panic() with a short summary.
 */
#ifndef AUREON_KERNEL_PANIC_H
#define AUREON_KERNEL_PANIC_H

#include <stdbool.h>

#include <stdint.h>

/*
 * Print "KERNEL PANIC: <reason>" and halt this CPU forever with interrupts
 * disabled. A NULL reason is reported as "(no reason given)".
 *
 * If a second panic happens while the first is being reported (for example,
 * a fault inside the reporting code), it halts immediately without printing
 * again, so a broken reporting path cannot recurse forever.
 */
__attribute__((noreturn)) void panic(const char *reason);

/* A panic has begun (the console then writes without its lock). */
bool panic_running(void);

/* The stack protector's canary, defined in panic.c and set by kmain(). */
extern uintptr_t __stack_chk_guard;

#endif /* AUREON_KERNEL_PANIC_H */
