/*
 * arch/x86_64/exceptions.c - CPU exception reporting. See exceptions.h.
 */
#include "arch/x86_64/exceptions.h"

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/idt.h"
#include "arch/x86_64/interrupt_frame.h"
#include "arch/x86_64/irq.h"
#include "kernel/panic.h"
#include "kernel/process/process.h"
#include "kernel/process/syscall.h"
#include "kernel/process/usercopy.h"
#include "kernel/ui/console.h"
#include "lib/format.h"

#include <stdint.h>

struct exception_info {
    const char *mnemonic;
    const char *name;
};

/* Intel SDM Vol. 3A, table 7-1. Reserved vectors keep a descriptive name. */
static const struct exception_info exception_table[IDT_EXCEPTION_COUNT] = {
    [0] = {"#DE", "Divide Error"},
    [1] = {"#DB", "Debug"},
    [2] = {"NMI", "Non-Maskable Interrupt"},
    [3] = {"#BP", "Breakpoint"},
    [4] = {"#OF", "Overflow"},
    [5] = {"#BR", "BOUND Range Exceeded"},
    [6] = {"#UD", "Invalid Opcode"},
    [7] = {"#NM", "Device Not Available"},
    [8] = {"#DF", "Double Fault"},
    [9] = {"---", "Coprocessor Segment Overrun (reserved)"},
    [10] = {"#TS", "Invalid TSS"},
    [11] = {"#NP", "Segment Not Present"},
    [12] = {"#SS", "Stack-Segment Fault"},
    [13] = {"#GP", "General Protection Fault"},
    [14] = {"#PF", "Page Fault"},
    [15] = {"---", "Reserved"},
    [16] = {"#MF", "x87 Floating-Point Error"},
    [17] = {"#AC", "Alignment Check"},
    [18] = {"#MC", "Machine Check"},
    [19] = {"#XM", "SIMD Floating-Point Exception"},
    [20] = {"#VE", "Virtualization Exception"},
    [21] = {"#CP", "Control Protection Exception"},
    [22] = {"---", "Reserved"},
    [23] = {"---", "Reserved"},
    [24] = {"---", "Reserved"},
    [25] = {"---", "Reserved"},
    [26] = {"---", "Reserved"},
    [27] = {"---", "Reserved"},
    [28] = {"#HV", "Hypervisor Injection Exception"},
    [29] = {"#VC", "VMM Communication Exception"},
    [30] = {"#SX", "Security Exception"},
    [31] = {"---", "Reserved"},
};

static volatile uint64_t breakpoint_count = 0;

uint64_t exceptions_breakpoint_count(void)
{
    return breakpoint_count;
}

/* Write " name=0x<16 hex digits>". */
static void write_register(const char *name, uint64_t value)
{
    char hex[FORMAT_HEX_U64_BUFFER_SIZE];

    format_hex_u64(hex, sizeof hex, value, 16);
    console_write(" ");
    console_write(name);
    console_write("=");
    console_write(hex);
}

static void report_exception(const struct interrupt_frame *frame)
{
    char hex[FORMAT_HEX_U64_BUFFER_SIZE];

    /* The vector comes from our own stubs, but check it rather than index the
     * table with an unvalidated value. */
    const struct exception_info unknown = {"???", "Unknown Vector"};
    const struct exception_info *info =
        frame->vector < IDT_EXCEPTION_COUNT ? &exception_table[frame->vector] : &unknown;

    /* The report is followed by a panic: draw it in red on screen. */
    console_set_alert(true);
    format_hex_u64(hex, sizeof hex, frame->vector, 2);
    console_write("\n[exception] ");
    console_write(info->mnemonic);
    console_write(" ");
    console_write(info->name);
    console_write(" (vector ");
    console_write(hex);
    console_write(")\n");

    console_write("[exception]");
    write_register("error", frame->error_code);
    if (frame->vector == EXCEPTION_VECTOR_PAGE_FAULT) {
        /* CR2 holds the faulting address. Read it before anything else can
         * fault and overwrite it. */
        write_register("cr2", cpu_read_cr2());
    }
    console_write("\n");

    console_write("[exception]");
    write_register("rip", frame->rip);
    write_register("cs", frame->cs);
    write_register("rflags", frame->rflags);
    console_write("\n[exception]");
    write_register("rsp", frame->rsp);
    write_register("ss", frame->ss);
    console_write("\n[exception]");
    write_register("rax", frame->rax);
    write_register("rbx", frame->rbx);
    write_register("rcx", frame->rcx);
    console_write("\n[exception]");
    write_register("rdx", frame->rdx);
    write_register("rsi", frame->rsi);
    write_register("rdi", frame->rdi);
    console_write("\n[exception]");
    write_register("rbp", frame->rbp);
    write_register("r8", frame->r8);
    write_register("r9", frame->r9);
    console_write("\n[exception]");
    write_register("r10", frame->r10);
    write_register("r11", frame->r11);
    write_register("r12", frame->r12);
    console_write("\n[exception]");
    write_register("r13", frame->r13);
    write_register("r14", frame->r14);
    write_register("r15", frame->r15);
    console_write("\n");
}

void interrupt_dispatch(struct interrupt_frame *frame)
{
    usercopy_interrupt_entry(); /* before anything can touch memory */
    if (frame->vector >= IDT_IRQ_BASE && frame->vector < IDT_IRQ_BASE + IDT_IRQ_COUNT) {
        irq_dispatch(frame);
        return;
    }
    if (frame->vector == EXCEPTION_VECTOR_BREAKPOINT) {
        /* INT3 is a trap: the saved RIP already points past the instruction,
         * so returning simply resumes execution. */
        breakpoint_count++;
        return;
    }

    if (frame->vector == IDT_SYSCALL_VECTOR) {
        syscall_dispatch(frame);
        return;
    }
    /* A program's first touch of a page it reserved with mmap. */
    if (frame->vector == EXCEPTION_VECTOR_PAGE_FAULT && (frame->cs & 3) == 3 &&
        (frame->error_code & 1) == 0 && process_demand_page(cpu_read_cr2())) {
        return;
    }
    /* These say that the machine or the kernel failed, whatever was running. */
    const bool program_at_fault = frame->vector != EXCEPTION_VECTOR_NMI &&
                                  frame->vector != EXCEPTION_VECTOR_DOUBLE_FAULT &&
                                  frame->vector != EXCEPTION_VECTOR_MACHINE_CHECK;
    if ((frame->cs & 3) == 3 && program_at_fault) {
        /* A user program's fault ends the program, not the kernel. */
        process_fault(frame->vector, frame->rip,
                      frame->vector == EXCEPTION_VECTOR_PAGE_FAULT ? cpu_read_cr2() : 0);
    }

    report_exception(frame);
    panic("unhandled CPU exception");
}
