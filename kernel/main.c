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
#include "drivers/serial/uart16550.h"
#include "kernel/version.h"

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

    uart16550_write("[boot] early initialization complete, halting\n");
    cpu_halt_forever();
}
