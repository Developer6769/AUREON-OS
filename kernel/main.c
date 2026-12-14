/*
 * kernel/main.c - AUREON OS kernel entry point.
 *
 * Limine loads the kernel ELF, switches the CPU to 64-bit long mode with paging
 * enabled, maps the kernel at its linked higher-half address, provides a stack
 * of at least 64 KiB, and jumps to kmain() (the ELF entry point named in
 * arch/x86_64/linker.ld). Interrupts are disabled and no IDT is loaded, so the
 * kernel must not enable interrupts until it installs its own (Milestone 0.2).
 *
 * The kernel talks to Limine through "requests": tagged structures placed in
 * the .limine_requests section, which the bootloader finds, validates and
 * answers before entry.
 */
#include "arch/x86_64/cpu.h"
#include "arch/x86_64/gdt.h"
#include "arch/x86_64/gdt_descriptor.h"
#include "arch/x86_64/tss.h"
#include "drivers/serial/uart16550.h"
#include "kernel/version.h"
#include "lib/format.h"

#include <limine.h>
#include <stdbool.h>
#include <stdint.h>

/*
 * Requested Limine base revision. Revision 6 is the newest defined by the
 * pinned protocol header; it fixes the machine state at entry most strictly
 * (e.g. RFLAGS, CR0/CR4/EFER contents, no IDT/TSS/LDT). A supporting bootloader
 * acknowledges it by overwriting the last element with 0.
 */
#define AUREON_LIMINE_BASE_REVISION 6

/* Two-step expansion so the macro's value, not its name, becomes a string. */
#define STRINGIFY_VALUE(x) #x
#define STRINGIFY(x)       STRINGIFY_VALUE(x)
#define BASE_REVISION_STR  STRINGIFY(AUREON_LIMINE_BASE_REVISION)

/*
 * Places an object in a Limine request section. The objects are volatile
 * because the bootloader, not the program, writes to them; "used" keeps the
 * compiler from discarding them, since no C code reads the markers.
 */
#define LIMINE_REQUEST_IN(section_name) __attribute__((used, section(section_name)))

LIMINE_REQUEST_IN(".limine_requests_start")
static volatile uint64_t limine_requests_start_marker[] = LIMINE_REQUESTS_START_MARKER;

LIMINE_REQUEST_IN(".limine_requests")
static volatile uint64_t limine_base_revision[] = LIMINE_BASE_REVISION(AUREON_LIMINE_BASE_REVISION);

LIMINE_REQUEST_IN(".limine_requests_end")
static volatile uint64_t limine_requests_end_marker[] = LIMINE_REQUESTS_END_MARKER;

/* Write " <name>=0x<selector>" to the serial port. */
static void log_selector(const char *name, uint16_t selector)
{
    char hex[FORMAT_HEX_U64_BUFFER_SIZE];

    format_hex_u64(hex, sizeof hex, selector, 2);
    uart16550_write(" ");
    uart16550_write(name);
    uart16550_write("=");
    uart16550_write(hex);
}

/*
 * Install the kernel's GDT, then read every segment register back from the CPU
 * to confirm the switch really happened, rather than trusting that it did.
 */
static void init_gdt(void)
{
    gdt_init();

    const uint16_t cs = cpu_read_cs();
    const uint16_t ds = cpu_read_ds();
    const uint16_t es = cpu_read_es();
    const uint16_t fs = cpu_read_fs();
    const uint16_t gs = cpu_read_gs();
    const uint16_t ss = cpu_read_ss();

    uart16550_write("[gdt] loaded:");
    log_selector("cs", cs);
    log_selector("ds", ds);
    log_selector("es", es);
    log_selector("fs", fs);
    log_selector("gs", gs);
    log_selector("ss", ss);
    uart16550_write("\n");

    const bool data_ok = ds == GDT_KERNEL_DATA_SELECTOR && es == GDT_KERNEL_DATA_SELECTOR &&
                         fs == GDT_KERNEL_DATA_SELECTOR && gs == GDT_KERNEL_DATA_SELECTOR &&
                         ss == GDT_KERNEL_DATA_SELECTOR;
    if (cs != GDT_KERNEL_CODE_SELECTOR || !data_ok) {
        uart16550_write("[gdt] FATAL: segment registers do not match the kernel GDT\n");
        cpu_halt_forever();
    }
}

/*
 * Install the TSS, then confirm the CPU accepted it: the task register must
 * hold the TSS selector, and LTR must have changed the descriptor's type in
 * the GDT from "available" to "busy", which only the CPU does.
 */
static void init_tss(void)
{
    tss_init();

    const uint16_t tr = cpu_read_task_register();
    const bool busy = gdt_tss_descriptor_type() == GDT_SYSTEM_TYPE_TSS_BUSY;

    uart16550_write("[tss] loaded:");
    log_selector("tr", tr);
    uart16550_write(busy ? " type=busy\n" : " type=NOT-busy\n");

    if (tr != GDT_TSS_SELECTOR || !busy) {
        uart16550_write("[tss] FATAL: the CPU did not accept the TSS\n");
        cpu_halt_forever();
    }
}

/* Entry point. Must never return: the return address Limine pushed is 0. */
__attribute__((noreturn)) void kmain(void);

__attribute__((noreturn)) void kmain(void)
{
    /*
     * Serial first: it needs nothing from the bootloader, so even a protocol
     * mismatch below can still be reported. If the UART is absent the write
     * calls are harmless no-ops.
     */
    uart16550_init();

    uart16550_write("\n" AUREON_NAME " " AUREON_VERSION_STRING "\n");

    if (!LIMINE_BASE_REVISION_SUPPORTED(limine_base_revision)) {
        uart16550_write("[boot] FATAL: Limine base revision " BASE_REVISION_STR " not supported\n");
        cpu_halt_forever();
    }
    uart16550_write("[boot] Limine base revision " BASE_REVISION_STR " accepted\n");

    init_gdt();
    init_tss();

    uart16550_write("[boot] early initialization complete, halting\n");
    cpu_halt_forever();
}
