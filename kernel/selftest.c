/*
 * kernel/selftest.c - Boot-time fault injection for testing. See selftest.h.
 *
 * Each trigger uses inline assembly rather than C: dividing by zero or
 * dereferencing an invalid pointer in C is undefined behaviour, which the
 * compiler may assume never happens and optimise away. Assembly makes the
 * faulting instruction explicit and guaranteed to execute.
 */
#include "kernel/selftest.h"

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/spinlock.h"
#include "arch/x86_64/tss.h"
#include "drivers/video/framebuffer.h"
#include "kernel/cmdline.h"
#include "kernel/panic.h"
#include "kernel/sched/sched.h"
#include "kernel/ui/console.h"
#include "mm/kheap.h"
#include "mm/pmm.h"
#include "mm/vmm.h"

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

/* A user page holding RET, in a new address space: with SMEP, calling it
 * from ring 0 must fault (an instruction fetch, error 0x11). */
static void trigger_smep(void)
{
    const uint64_t address = 0x400000;
    const uint64_t space = vmm_space_create();
    uint8_t *page = (uint8_t *)(uintptr_t)vmm_space_map_new(space, address, 0);
    if (space == 0 || page == NULL) {
        panic("selftest: no memory for the user page");
    }
    page[0] = 0xc3; /* ret */
    vmm_space_switch(space);
    __asm__ volatile("call *%0" : : "r"(address) : "memory");
}

/* A user page in a new address space: with SMAP, reading it from ring 0
 * outside usercopy must fault (a read of a present page, error 0x1). */
static void trigger_smap(void)
{
    const uint64_t address = 0x400000;
    const uint64_t space = vmm_space_create();
    uint8_t *page = (uint8_t *)(uintptr_t)vmm_space_map_new(space, address, 0);
    if (space == 0 || page == NULL) {
        panic("selftest: no memory for the user page");
    }
    page[0] = 0x2a;
    vmm_space_switch(space);
    const uint8_t value = *(const volatile uint8_t *)(uintptr_t)address;
    console_write(value == 0x2a ? "[selftest] smap: user page read from ring 0\n"
                                : "[selftest] smap: user page read gave a wrong value\n");
}

/* Write past a local array into the canary: the return must panic. The
 * pointer goes through asm so the compiler cannot see the overflow. */
__attribute__((noinline)) static void trigger_stack_smash(void)
{
    volatile char buffer[16];
    volatile char *p = buffer;
    __asm__ volatile("" : "+r"(p));
    for (int i = 0; i < 32; i++) {
        p[i] = 'A';
    }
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

/*
 * Run on the double fault stack itself, 64 bytes above its bottom, and push
 * until RSP reaches its guard page. The page fault cannot be pushed there,
 * so it becomes a double fault, which reloads RSP from the top of the same
 * stack; the report then shows where the overflow stopped.
 */
static void trigger_ist_stack_overflow(void)
{
    const uint64_t start = VMM_STACK_BOTTOM(TSS_IST_DOUBLE_FAULT) + 64;
    __asm__ volatile("mov %0, %%rsp\n\t"
                     "1:\n\t"
                     "pushq $0\n\t"
                     "jmp 1b"
                     :
                     : "r"(start)
                     : "memory");
}

/* Allocate one page and write just below it, into its guard page. */
static void trigger_alloc_guard_write(void)
{
    const uint64_t address = vmm_alloc_pages(1);
    if (address == 0) {
        panic("self-test: vmm_alloc_pages failed");
    }
    __asm__ volatile("movq $0, (%0)" : : "r"(address - 8) : "memory");
}

/* Free an allocation with the wrong page count. */
static void trigger_bad_free(void)
{
    const uint64_t address = vmm_alloc_pages(2);
    if (address == 0) {
        panic("self-test: vmm_alloc_pages failed");
    }
    vmm_free_pages(address, 1);
}

static void *checked_kmalloc(size_t size)
{
    void *memory = kmalloc(size);
    if (memory == NULL) {
        panic("self-test: kmalloc failed");
    }
    return memory;
}

static void trigger_heap_double_free(void)
{
    void *block = checked_kmalloc(64);
    kfree(block);
    kfree(block);
}

static void trigger_mutex_not_owner(void)
{
    static struct mutex never_locked = MUTEX_INIT("selftest");
    mutex_unlock(&never_locked);
}

/* A lock this CPU already holds would never come free: it must panic with
 * the lock's name, not spin (the check is per CPU since APs start). */
static void trigger_lock_twice(void)
{
    static struct spinlock lock = SPINLOCK_INIT("selftest: lock taken twice on one CPU");
    const bool enabled = spin_lock_irqsave(&lock);
    (void)spin_lock_irqsave(&lock);
    spin_unlock_irqrestore(&lock, enabled);
}

/* CPU 0 keeps a spinlock; a thread on CPU 1 waits for it until the
 * deadlock check reports. */
static struct spinlock deadlock_lock = SPINLOCK_INIT("selftest: deadlock lock");

static void deadlock_waiter(void *argument)
{
    (void)argument;
    const bool enabled = spin_lock_irqsave(&deadlock_lock);
    spin_unlock_irqrestore(&deadlock_lock, enabled);
}

static void trigger_lock_deadlock(void)
{
    const bool enabled = spin_lock_irqsave(&deadlock_lock);
    cpu_interrupts_restore(enabled); /* held for good; CPU 0 goes on */
    if (sched_spawn_on(1, "deadlock", deadlock_waiter, NULL) == 0) {
        panic("selftest: lock-deadlock needs a second CPU");
    }
    for (;;) {
        sched_sleep(100);
    }
}

static void trigger_heap_bad_free(void)
{
    uint64_t on_stack[4] __attribute__((aligned(16))) = {0};
    kfree(on_stack);
}

/* 32 bytes of payload fill a 48-byte block exactly, so the next 8 bytes are
 * the next block's header. Volatile, so the compiler keeps the overflow. */
static void trigger_heap_overflow(void)
{
    volatile unsigned char *first = checked_kmalloc(32);
    void *second = checked_kmalloc(32);
    for (int i = 0; i < 40; i++) {
        first[i] = 0x41;
    }
    kfree(second);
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

/*
 * Raise the vector of IRQ 3 (COM2, unused) in software. No handler is
 * registered for it, so irq_dispatch() must report it and panic. The PIC is
 * not involved, so nothing needs an end of interrupt. (IRQ 1 was used
 * until the keyboard driver took it.)
 */
static void trigger_unhandled_irq(void)
{
    __asm__ volatile("int $0x23" : : : "memory");
}

/*
 * Make the framebuffer console's drawing fault: every pixel write now goes
 * to an unmapped address. The next character reaches the serial port, then
 * faults while being drawn. The exception report draws once more (one
 * nested call is allowed) and faults again; the report of that fault finds
 * the console two calls deep, gives up the screen and goes to serial only.
 * Without that limit, each report faults again before it prints anything:
 * removing it on purpose left the serial port with no report at all.
 */
static void trigger_framebuffer_fault(void)
{
    framebuffer_redirect_for_selftest(UNMAPPED_ADDRESS);
    console_write("[selftest] this line cannot be drawn\n");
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
    {"ist-stack-overflow", trigger_ist_stack_overflow},
    {"vmm-alloc-guard", trigger_alloc_guard_write},
    {"vmm-bad-free", trigger_bad_free},
    {"heap-double-free", trigger_heap_double_free},
    {"heap-bad-free", trigger_heap_bad_free},
    {"heap-overflow", trigger_heap_overflow},
    {"irq-unhandled", trigger_unhandled_irq},
    {"fb-fault", trigger_framebuffer_fault},
    {"mutex-not-owner", trigger_mutex_not_owner},
    {"lock-twice", trigger_lock_twice},
    {"lock-deadlock", trigger_lock_deadlock},
    {"smep", trigger_smep},
    {"smap", trigger_smap},
    {"stack-smash", trigger_stack_smash},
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
            /* No timer tick may land in the middle of a fault: the stack
             * overflow cases expect an exact RSP in the report, and a tick
             * on a nearly full stack would fault earlier and elsewhere. */
            cpu_disable_interrupts();
            console_write("[selftest] triggering ");
            console_write(cases[i].name);
            console_write("\n");
            cases[i].trigger();
            panic("self-test fault did not occur");
        }
    }
    panic("unknown selftest= case on the kernel command line");
}
