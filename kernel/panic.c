/*
 * kernel/panic.c - Unrecoverable error handling. See panic.h.
 */
#include "kernel/panic.h"

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/smp.h"
#include "kernel/ui/console.h"

#include <stdbool.h>
#include <stddef.h>

/*
 * Set on the first panic, by an atomic exchange: of CPUs that panic at once,
 * one reports and stops the others.
 */
static volatile bool panic_in_progress = false;

__attribute__((noreturn)) void panic(const char *reason)
{
    /* No interrupt may run kernel code on top of a failed state. */
    __asm__ volatile("cli" : : : "memory");

    /* One CPU reports; another that panics meanwhile just stops. */
    if (__atomic_exchange_n(&panic_in_progress, true, __ATOMIC_SEQ_CST)) {
        cpu_halt_forever();
    }
    smp_stop_others();

    console_set_alert(true);
    console_write("\n[panic] KERNEL PANIC: ");
    console_write(reason != NULL ? reason : "(no reason given)");
    console_write("\n[panic] system halted\n");

    cpu_halt_forever();
}

bool panic_running(void)
{
    return panic_in_progress;
}

/* The stack protector's canary (-mstack-protector-guard=global). Set from
 * random_u64() at the top of kmain(); the low byte is kept zero so a string
 * copy cannot write it back. */
uintptr_t __stack_chk_guard = 0x595e9fbd94fda700ull;

__attribute__((noreturn)) void __stack_chk_fail(void);

__attribute__((noreturn)) void __stack_chk_fail(void)
{
    panic("stack smashing detected (stack protector canary overwritten)");
}
