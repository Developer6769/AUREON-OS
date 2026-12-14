/*
 * kernel/selftest.c - Boot-time fault injection for testing. See selftest.h.
 *
 * Each trigger uses inline assembly rather than C: dividing by zero or
 * dereferencing an invalid pointer in C is undefined behaviour, which the
 * compiler may assume never happens and optimise away. Assembly makes the
 * faulting instruction explicit and guaranteed to execute.
 */
#include "kernel/selftest.h"

#include "drivers/serial/uart16550.h"
#include "kernel/cmdline.h"
#include "kernel/panic.h"
#include "mm/pmm.h"

#include <stddef.h>
#include <stdint.h>

/*
 * Bits 47-63 of an x86_64 address must all equal bit 47 ("canonical form").
 * 0x0000800000000000 has bit 47 set and bits 48-63 clear: non-canonical, so
 * any access to it raises #GP before paging is even consulted.
 */
#define NON_CANONICAL_ADDRESS 0x0000800000000000ull

/*
 * A canonical lower-half address far above any RAM QEMU is given (256 MiB),
 * so neither Limine's identity map nor its higher-half direct map covers it:
 * accessing it raises #PF with CR2 set to this value.
 */
#define UNMAPPED_ADDRESS 0x0000700000000000ull

/* Section boundaries from arch/x86_64/linker.ld. */
extern char __text_start[], __data_start[];

static void trigger_divide_error(void)
{
    __asm__ volatile("xor %%ecx, %%ecx\n\t"
                     "div %%ecx"
                     :
                     :
                     : "rax", "rcx", "rdx", "memory");
}

static void trigger_invalid_opcode(void)
{
    __asm__ volatile("ud2" : : : "memory");
}

static void trigger_general_protection(void)
{
    __asm__ volatile("mov (%0), %%rax" : : "r"(NON_CANONICAL_ADDRESS) : "rax", "memory");
}

static void trigger_page_fault(void)
{
    __asm__ volatile("mov (%0), %%rax" : : "r"(UNMAPPED_ADDRESS) : "rax", "memory");
}

/*
 * Point RSP at unmapped memory, then raise #BP. The CPU cannot push the #BP
 * frame, so it raises #PF; it cannot push the #PF frame either, so it raises
 * a double fault. Only the switch to the IST1 stack lets that be reported.
 * The original RSP is never restored: this path always ends in a panic.
 */
static void trigger_double_fault(void)
{
    __asm__ volatile("mov %0, %%rsp\n\t"
                     "int3"
                     :
                     : "r"(UNMAPPED_ADDRESS)
                     : "memory");
}

/* Text is mapped read+execute: the write must fault. */
static void trigger_write_to_text(void)
{
    __asm__ volatile("movb $0xcc, (%0)" : : "r"(__text_start) : "memory");
}

/* Data is mapped no-execute: the instruction fetch must fault. Nothing is
 * executed there, so the bytes at that address do not matter. */
static void trigger_execute_data(void)
{
    __asm__ volatile("call *%0" : : "r"(__data_start) : "memory");
}

/* Push until the stack pointer reaches the unmapped guard page. The loop is
 * in assembly so the compiler cannot reason about it or remove it. */
static void trigger_kernel_stack_overflow(void)
{
    __asm__ volatile("1:\n\t"
                     "pushq $0\n\t"
                     "jmp 1b"
                     :
                     :
                     : "memory");
}

/* Allocate a page and free it twice; the second free must panic. */
static void trigger_pmm_double_free(void)
{
    const uint64_t page = pmm_alloc_page();
    if (page == PMM_NO_PAGE) {
        panic("self-test: no page to double-free");
    }
    pmm_free_page(page);
    pmm_free_page(page);
}

struct selftest_case {
    const char *name;
    void (*trigger)(void);
};

static const struct selftest_case cases[] = {
    {"fault-de", trigger_divide_error},
    {"fault-ud", trigger_invalid_opcode},
    {"fault-gp", trigger_general_protection},
    {"fault-pf", trigger_page_fault},
    {"fault-df", trigger_double_fault},
    {"pmm-double-free", trigger_pmm_double_free},
    {"vmm-write-text", trigger_write_to_text},
    {"vmm-exec-data", trigger_execute_data},
    {"kernel-stack-overflow", trigger_kernel_stack_overflow},
};

void selftest_run_requested(const char *cmdline)
{
    const char *value;
    size_t value_length;

    if (!cmdline_find(cmdline, "selftest", &value, &value_length)) {
        return;
    }

    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        if (cmdline_value_equals(cmdline, "selftest", cases[i].name)) {
            uart16550_write("[selftest] triggering ");
            uart16550_write(cases[i].name);
            uart16550_write("\n");
            cases[i].trigger();
            panic("self-test fault did not occur");
        }
    }
    panic("unknown selftest= case on the kernel command line");
}
