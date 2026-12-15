/*
 * kernel/panic.c - Unrecoverable error handling. See panic.h.
 */
#include "kernel/panic.h"

#include "arch/x86_64/cpu.h"
#include "kernel/console.h"

#include <stdbool.h>
#include <stddef.h>

/*
 * Set on the first panic. Only the boot CPU runs today, so a plain flag is
 * enough; with more CPUs this must become an atomic exchange, and the other
 * CPUs must be stopped.
 */
static volatile bool panic_in_progress = false;

__attribute__((noreturn)) void panic(const char *reason)
{
    /* No interrupt may run kernel code on top of a failed state. */
    __asm__ volatile("cli" : : : "memory");

    if (panic_in_progress) {
        cpu_halt_forever();
    }
    panic_in_progress = true;

    console_set_alert(true);
    console_write("\n[panic] KERNEL PANIC: ");
    console_write(reason != NULL ? reason : "(no reason given)");
    console_write("\n[panic] system halted\n");

    cpu_halt_forever();
}
