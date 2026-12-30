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
#include "arch/x86_64/cpuid.h"
#include "arch/x86_64/exceptions.h"
#include "arch/x86_64/gdt.h"
#include "arch/x86_64/gdt_descriptor.h"
#include "arch/x86_64/idt.h"
#include "arch/x86_64/irq.h"
#include "arch/x86_64/lapic.h"
#include "arch/x86_64/pic.h"
#include "arch/x86_64/smp.h"
#include "arch/x86_64/tss.h"
#include "drivers/input/i8042.h"
#include "drivers/input/keyboard.h"
#include "drivers/net/e1000.h"
#include "drivers/net/nic.h"
#include "drivers/net/virtio_net.h"
#include "drivers/pci/iommu.h"
#include "drivers/pci/pci.h"
#include "drivers/serial/uart16550.h"
#include "drivers/storage/ahci.h"
#include "drivers/storage/nvme.h"
#include "drivers/timer/pit.h"
#include "drivers/usb/xhci.h"
#include "drivers/video/fb_console.h"
#include "drivers/video/framebuffer.h"
#include "kernel/cmdline.h"
#include "kernel/fs/boot_files.h"
#include "kernel/fs/vfs.h"
#include "kernel/net/net.h"
#include "kernel/panic.h"
#include "kernel/power/acpi.h"
#include "kernel/power/battery.h"
#include "kernel/process/pipe.h"
#include "kernel/process/usercopy.h"
#include "kernel/random.h"
#include "kernel/sched/sched.h"
#include "kernel/sched/waitq.h"
#include "kernel/selftest.h"
#include "kernel/ui/console.h"
#include "kernel/ui/shell.h"
#include "kernel/version.h"
#include "lib/format.h"
#include "mm/kheap.h"
#include "mm/memmap.h"
#include "mm/pmm.h"
#include "mm/vmm.h"

#include <limine.h>
#include <stdbool.h>
#include <stddef.h>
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

/* The `cmdline:` option of the boot entry in limine.conf. */
LIMINE_REQUEST_IN(".limine_requests")
static volatile struct limine_executable_cmdline_request cmdline_request = {
    .id = LIMINE_EXECUTABLE_CMDLINE_REQUEST_ID,
    .revision = 0,
};

/* Physical memory regions and their types. */
LIMINE_REQUEST_IN(".limine_requests")
static volatile struct limine_memmap_request memmap_request = {
    .id = LIMINE_MEMMAP_REQUEST_ID,
    .revision = 0,
};

/*
 * The higher-half direct map: all physical memory mapped at one fixed
 * virtual offset, which is how the kernel reaches a physical address.
 */
LIMINE_REQUEST_IN(".limine_requests")
static volatile struct limine_hhdm_request hhdm_request = {
    .id = LIMINE_HHDM_REQUEST_ID,
    .revision = 0,
};

/* Where the kernel image was loaded, physically and virtually. */
LIMINE_REQUEST_IN(".limine_requests")
static volatile struct limine_executable_address_request executable_address_request = {
    .id = LIMINE_EXECUTABLE_ADDRESS_REQUEST_ID,
    .revision = 0,
};

/* The framebuffer the firmware set up, for text on screen. */
LIMINE_REQUEST_IN(".limine_requests")
static volatile struct limine_framebuffer_request framebuffer_request = {
    .id = LIMINE_FRAMEBUFFER_REQUEST_ID,
    .revision = 0,
};

/* The kernel's own file, and the modules loaded with it (boot/limine.conf):
 * what `install` copies onto a disk. */
LIMINE_REQUEST_IN(".limine_requests")
static volatile struct limine_executable_file_request executable_file_request = {
    .id = LIMINE_EXECUTABLE_FILE_REQUEST_ID,
    .revision = 0,
};

LIMINE_REQUEST_IN(".limine_requests")
static volatile struct limine_module_request module_request = {
    .id = LIMINE_MODULE_REQUEST_ID,
    .revision = 0,
};

/* The ACPI tables' root pointer (kernel/power/acpi.c). */
LIMINE_REQUEST_IN(".limine_requests")
static volatile struct limine_rsdp_request rsdp_request = {
    .id = LIMINE_RSDP_REQUEST_ID,
    .revision = 0,
};

/* The other CPUs: Limine starts and parks them (arch/x86_64/smp.c). */
LIMINE_REQUEST_IN(".limine_requests")
static volatile struct limine_mp_request mp_request = {
    .id = LIMINE_MP_REQUEST_ID, .revision = 0, .flags = 0, /* xAPIC: x2APIC is not supported */
};

LIMINE_REQUEST_IN(".limine_requests_end")
static volatile uint64_t limine_requests_end_marker[] = LIMINE_REQUESTS_END_MARKER;

/* Longest command line echoed in the boot log; the rest is elided. */
#define CMDLINE_LOG_MAX_CHARS 200

/*
 * The kernel's own copy of the command line. Limine's string lives in
 * bootloader-reclaimable memory, which is freed later in boot, so the kernel
 * keeps a copy. At most CMDLINE_MAX_LENGTH bytes are examined anyway (see
 * cmdline.h), so nothing that matters is lost by the bound.
 */
static char cmdline_copy[CMDLINE_MAX_LENGTH + 1];

/*
 * Copy the command line from Limine and return the copy, or "" if the
 * bootloader gave none. Never NULL; always NUL-terminated.
 */
static const char *boot_cmdline(void)
{
    const struct limine_executable_cmdline_response *response = cmdline_request.response;

    if (response == NULL || response->cmdline == NULL) {
        return "";
    }
    size_t i = 0;
    for (; i < CMDLINE_MAX_LENGTH && response->cmdline[i] != '\0'; i++) {
        cmdline_copy[i] = response->cmdline[i];
    }
    cmdline_copy[i] = '\0';
    return cmdline_copy;
}

/*
 * Echo the command line to the boot log. It is untrusted input, so the output
 * is capped, and anything other than printable ASCII is shown as '?' so it
 * cannot inject terminal control sequences into the log.
 */
static void log_cmdline(const char *cmdline)
{
    console_write("[boot] command line: \"");
    size_t i = 0;
    for (; i < CMDLINE_LOG_MAX_CHARS && cmdline[i] != '\0'; i++) {
        const char c = cmdline[i];
        console_putc(c >= ' ' && c <= '~' ? c : '?');
    }
    console_write(cmdline[i] != '\0' ? "...\"\n" : "\"\n");
}

/* Write " <name>=0x<selector>" to the serial port. */
static void log_selector(const char *name, uint16_t selector)
{
    char hex[FORMAT_HEX_U64_BUFFER_SIZE];

    format_hex_u64(hex, sizeof hex, selector, 2);
    console_write(" ");
    console_write(name);
    console_write("=");
    console_write(hex);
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

    console_write("[gdt] loaded:");
    log_selector("cs", cs);
    log_selector("ds", ds);
    log_selector("es", es);
    log_selector("fs", fs);
    log_selector("gs", gs);
    log_selector("ss", ss);
    console_write("\n");

    const bool data_ok = ds == GDT_KERNEL_DATA_SELECTOR && es == GDT_KERNEL_DATA_SELECTOR &&
                         fs == GDT_KERNEL_DATA_SELECTOR && gs == GDT_KERNEL_DATA_SELECTOR &&
                         ss == GDT_KERNEL_DATA_SELECTOR;
    if (cs != GDT_KERNEL_CODE_SELECTOR || !data_ok) {
        panic("segment registers do not match the kernel GDT");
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

    console_write("[tss] loaded:");
    log_selector("tr", tr);
    console_write(busy ? " type=busy\n" : " type=NOT-busy\n");

    if (tr != GDT_TSS_SELECTOR || !busy) {
        panic("the CPU did not accept the TSS");
    }
}

/* Install the IDT and confirm with SIDT that the CPU now uses it. */
static void init_idt(void)
{
    idt_init();
    if (!idt_is_loaded()) {
        panic("IDTR does not point at the kernel IDT");
    }
    console_write("[idt] loaded: 32 exception gates, 23 IRQ gates, limit=0x0fff\n");
}

/*
 * Move the legacy PICs' IRQs off the exception vectors, with every line
 * masked, and read the mask registers back: if the chips did not take the
 * init sequence, a stray IRQ could later arrive as a fake CPU exception.
 */
static void init_pic(void)
{
    pic_init();
    if (pic_read_masks() != 0xffff) {
        panic("the PICs did not accept their configuration");
    }
    console_write("[pic] IRQ 0-15 remapped to vectors 0x20-0x2f, all masked\n");
}

/*
 * Exercise the whole exception path once, end to end: INT3 enters through the
 * IDT gate and the assembly stub, reaches the C dispatcher, and must return
 * with IRETQ to the next instruction with every register intact.
 *
 * R8 and R11 are caller-saved: the C handler may freely overwrite them, so
 * only the stub's save/restore can preserve them. Each gets a different
 * marker, so a restore that mixed up the two would be caught too.
 */
static void idt_self_test(void)
{
    const uint64_t r8_marker = 0x0123456789abcdefull;
    const uint64_t r11_marker = 0xfedcba9876543210ull;
    const uint64_t count_before = exceptions_breakpoint_count();
    uint64_t r8_after;
    uint64_t r11_after;

    __asm__ volatile("mov %2, %%r8\n\t"
                     "mov %3, %%r11\n\t"
                     "int3\n\t"
                     "mov %%r8, %0\n\t"
                     "mov %%r11, %1"
                     : "=&r"(r8_after), "=&r"(r11_after)
                     : "r"(r8_marker), "r"(r11_marker)
                     : "r8", "r11", "memory");

    if (exceptions_breakpoint_count() != count_before + 1) {
        panic("IDT self-test: breakpoint handler did not run exactly once");
    }
    if (r8_after != r8_marker || r11_after != r11_marker) {
        panic("IDT self-test: registers were not preserved across the exception");
    }
    console_write("[idt] self-test: int3 handled, execution resumed, registers preserved\n");
}

/*
 * Log the physical memory map and the HHDM offset. Both are required for
 * memory management, so a bootloader that does not provide them is fatal.
 */
static void init_memory_info(void)
{
    const struct limine_memmap_response *memmap = memmap_request.response;
    const struct limine_hhdm_response *hhdm = hhdm_request.response;
    char hex[FORMAT_HEX_U64_BUFFER_SIZE];

    if (memmap == NULL || memmap->entries == NULL || memmap->entry_count == 0) {
        panic("the bootloader provided no memory map");
    }
    if (hhdm == NULL) {
        panic("the bootloader provided no higher-half direct map");
    }

    format_hex_u64(hex, sizeof hex, hhdm->offset, 16);
    console_write("[boot] HHDM offset ");
    console_write(hex);
    console_write("\n");

    if (memmap_log(memmap) == 0) {
        panic("the memory map has no usable memory");
    }
    pmm_init(memmap, hhdm->offset);
}

/*
 * Exercise the physical memory manager once: two allocations must be
 * distinct, page-aligned pages that hold what is written to them through the
 * HHDM, and freeing both must restore the free count exactly.
 */
static void pmm_self_test(void)
{
    const uint64_t free_before = pmm_free_page_count();
    const uint64_t first = pmm_alloc_page();
    const uint64_t second = pmm_alloc_page();

    if (first == PMM_NO_PAGE || second == PMM_NO_PAGE) {
        panic("PMM self-test: allocation failed");
    }
    if (first == second || first % PMM_PAGE_SIZE != 0 || second % PMM_PAGE_SIZE != 0) {
        panic("PMM self-test: pages are not distinct and page-aligned");
    }
    if (pmm_free_page_count() != free_before - 2) {
        panic("PMM self-test: free count did not drop by two");
    }

    /* Fill each whole page with its own pattern, then check both: overlap or
     * an unmapped page would show up here (or fault). */
    volatile uint64_t *const a = pmm_physical_to_virtual(first);
    volatile uint64_t *const b = pmm_physical_to_virtual(second);
    const size_t words = PMM_PAGE_SIZE / sizeof(uint64_t);
    for (size_t i = 0; i < words; i++) {
        a[i] = 0xa5a5a5a500000000ull | i;
        b[i] = 0x5a5a5a5a00000000ull | i;
    }
    for (size_t i = 0; i < words; i++) {
        if (a[i] != (0xa5a5a5a500000000ull | i) || b[i] != (0x5a5a5a5a00000000ull | i)) {
            panic("PMM self-test: page contents were not preserved");
        }
    }

    pmm_free_page(second);
    pmm_free_page(first);
    if (pmm_free_page_count() != free_before) {
        panic("PMM self-test: free count was not restored");
    }
    console_write("[pmm] self-test: 2 pages allocated, written, verified and freed\n");
}

/* Pages per guarded IST stack: the same 16 KiB as the early-boot stacks. */
#define IST_STACK_PAGES (TSS_IST_STACK_SIZE / PMM_PAGE_SIZE)

/*
 * Replace the early-boot IST stacks, which have no guard pages, with mapped
 * stacks that do. IST slot n uses kernel stack slot n (slot 0 is the boot
 * stack), so every one has its own guard page directly below it.
 */
static void init_guarded_ist_stacks(void)
{
    char hex[FORMAT_HEX_U64_BUFFER_SIZE];

    console_write("[tss] IST stacks moved to guarded mappings:");
    for (unsigned int slot = 1; slot <= TSS_IST_STACK_COUNT; slot++) {
        const uint64_t top = vmm_map_stack(slot, IST_STACK_PAGES);
        tss_set_ist_stack(slot, top);
        if (tss_ist_stack(slot) != top) {
            panic("the TSS did not take the new IST stack");
        }
        format_hex_u64(hex, sizeof hex, top, 16);
        console_write(" ");
        console_write(hex);
    }
    console_write("\n");
}

/*
 * SMEP: the processor refuses to run code in user pages while in ring 0,
 * so a kernel bug cannot be made to jump into a program's memory. CPUID
 * leaf 7 says whether the processor has it (EBX bit 7).
 */
static void init_smep(void)
{
    const bool has_leaf_7 = cpuid(0).eax >= 7;
    if (!has_leaf_7 || (cpuid(7).ebx & (1u << 7)) == 0) {
        console_write("[cpu] SMEP: not supported by this processor\n");
        return;
    }
    cpu_write_cr4(cpu_read_cr4() | CPU_CR4_SMEP);
    if ((cpu_read_cr4() & CPU_CR4_SMEP) == 0) {
        panic("SMEP was not enabled");
    }
    console_write("[cpu] SMEP on: ring 0 cannot run code in user pages\n");
}

/*
 * FPU and SSE: on, for programs. The kernel is built without them
 * (-mno-sse -mno-80387), so the registers are only ever a program's; the
 * scheduler saves and restores them at every switch (FXSAVE), so a program
 * neither sees nor changes another's. Set before the other CPUs start:
 * they copy this CPU's CR0 and CR4.
 */
static void init_fpu(void)
{
    uint64_t cr0 = cpu_read_cr0();
    cr0 &= ~(CPU_CR0_EM | CPU_CR0_TS);
    cr0 |= CPU_CR0_MP | CPU_CR0_NE;
    cpu_write_cr0(cr0);
    cpu_write_cr4(cpu_read_cr4() | CPU_CR4_OSFXSR | CPU_CR4_OSXMMEXCPT);
    __asm__ volatile("fninit");
    console_write("[cpu] FPU and SSE on for programs: saved and restored at every thread "
                  "switch\n");
}

/*
 * SMAP: the processor refuses ring 0 reads and writes of user pages unless
 * RFLAGS.AC is set, which only kernel/process/usercopy.c does, around its checked
 * copies. A kernel bug cannot then be made to use a program's memory as
 * kernel data. CPUID leaf 7 says whether the processor has it (EBX bit 20).
 */
static void init_smap(void)
{
    const bool has_leaf_7 = cpuid(0).eax >= 7;
    if (!has_leaf_7 || (cpuid(7).ebx & (1u << 20)) == 0) {
        console_write("[cpu] SMAP: not supported by this processor\n");
        return;
    }
    cpu_write_cr4(cpu_read_cr4() | CPU_CR4_SMAP);
    if ((cpu_read_cr4() & CPU_CR4_SMAP) == 0) {
        panic("SMAP was not enabled");
    }
    cpu_clac();
    usercopy_enable_smap();
    console_write("[cpu] SMAP on: ring 0 reaches user pages only through usercopy\n");
}

/*
 * UMIP: the processor refuses SGDT, SIDT, SLDT, SMSW and STR in ring 3, which
 * otherwise tell any program where the kernel's tables are and what is in
 * CR0. CPUID leaf 7 says whether the processor has it (ECX bit 2).
 */
static void init_umip(void)
{
    const bool has_leaf_7 = cpuid(0).eax >= 7;
    if (!has_leaf_7 || (cpuid(7).ecx & (1u << 2)) == 0) {
        console_write("[cpu] UMIP: not supported by this processor\n");
        return;
    }
    cpu_write_cr4(cpu_read_cr4() | CPU_CR4_UMIP);
    if ((cpu_read_cr4() & CPU_CR4_UMIP) == 0) {
        panic("UMIP was not enabled");
    }
    console_write("[cpu] UMIP on: programs cannot read where the kernel's tables are\n");
}

/* Replace Limine's page tables with the kernel's own. */
static void init_virtual_memory(void)
{
    const struct limine_executable_address_response *kernel = executable_address_request.response;

    if (kernel == NULL) {
        panic("the bootloader did not report the kernel's load address");
    }
    vmm_init(memmap_request.response, kernel->physical_base, kernel->virtual_base);
    vmm_self_test();
    init_smep();
    init_smap();
    init_umip();
    init_fpu();
    init_guarded_ist_stacks();
    kheap_init();
    kheap_self_test();
}

/*
 * Map the framebuffer and start the text console on it. A machine without
 * one still boots: the reason is logged and the shell uses serial only.
 * Must run before bootloader memory is reclaimed: Limine's response is there.
 */
static void init_framebuffer(void)
{
    char number[FORMAT_DEC_U64_BUFFER_SIZE];

    const struct limine_framebuffer_response *response = framebuffer_request.response;
    const enum framebuffer_result result =
        framebuffer_init(response, hhdm_request.response->offset);
    if (result != FRAMEBUFFER_OK) {
        console_write("[fb] not available: ");
        console_write(framebuffer_result_name(result));
        console_write("\n");
        return;
    }
    if (!fb_console_init()) {
        console_write("[fb] not available: too small for a text console\n");
        return;
    }
    fb_console_set_title(AUREON_NAME " " AUREON_VERSION_STRING, NULL);
    const struct framebuffer_info *fb = framebuffer_get();
    console_write("[fb] ");
    format_dec_u64(number, sizeof number, fb->width);
    console_write(number);
    console_write("x");
    format_dec_u64(number, sizeof number, fb->height);
    console_write(number);
    console_write(", 32 bpp: text console of ");
    format_dec_u64(number, sizeof number, fb_console_columns());
    console_write(number);
    console_write("x");
    format_dec_u64(number, sizeof number, fb_console_rows());
    console_write(number);
    console_write(" cells, ");
    format_dec_u64(number, sizeof number, fb_console_cell_width());
    console_write(number);
    console_write("x");
    format_dec_u64(number, sizeof number, fb_console_cell_height());
    console_write(number);
    console_write(" pixels each, at (");
    format_dec_u64(number, sizeof number, fb_console_origin_x());
    console_write(number);
    console_write(", ");
    format_dec_u64(number, sizeof number, fb_console_origin_y());
    console_write(number);
    console_write(")\n");
}

/*
 * Put the local APIC in virtual wire mode, so the PIC's interrupts reach
 * the CPU: the firmware leaves its LINT0 input masked.
 */
static void init_lapic(void)
{
    char hex[FORMAT_HEX_U64_BUFFER_SIZE];

    lapic_init();
    console_write("[lapic] registers at ");
    format_hex_u64(hex, sizeof hex, lapic_physical_base(), 16);
    console_write(hex);
    console_write(" mapped at ");
    format_hex_u64(hex, sizeof hex, lapic_virtual_base(), 16);
    console_write(hex);
    console_write(", virtual wire mode: LINT0 ExtINT, LINT1 NMI\n");
}

/* The timer rate: 100 Hz, a 10 ms tick. */
#define TIMER_HZ 100

/* Ticks the timer self-test waits for: 100 ms at 100 Hz. */
#define TIMER_SELF_TEST_TICKS 10

/*
 * TSC cycles the self-test waits for those ticks before it gives up: 2^34,
 * over 5 seconds at 3 GHz, far more than 100 ms even under emulation. Without
 * the bound, a timer that never fires would hang the boot instead of
 * reporting it.
 */
#define TIMER_SELF_TEST_TSC_LIMIT (1ull << 34)

/*
 * Start the PIT on IRQ 0, check that only that line was unmasked, and enable
 * interrupts.
 */
static void init_timer(void)
{
    char number[FORMAT_DEC_U64_BUFFER_SIZE];

    pit_init(TIMER_HZ);
    if (pic_read_masks() != 0xfffe) {
        panic("IRQ 0 is not the only unmasked PIC line");
    }
    console_write("[pit] channel 0 at 100 Hz: divisor ");
    format_dec_u64(number, sizeof number, pit_divisor());
    console_write(number);
    console_write(", tick ");
    format_dec_u64(number, sizeof number, pit_tick_length_ns());
    console_write(number);
    console_write(" ns, IRQ 0 unmasked\n");

    cpu_enable_interrupts();
    if ((cpu_read_rflags() & CPU_RFLAGS_IF) == 0) {
        panic("interrupts are still disabled after STI");
    }
}

/*
 * Wait for timer ticks with interrupts enabled. Each tick is a real hardware
 * interrupt through the PIC, the IDT gate, the stub and the dispatcher, so
 * this proves the whole IRQ path, including the end of interrupt: without
 * it the PIC would deliver only the first tick.
 */
static void timer_self_test(void)
{
    const uint64_t start_tick = pit_ticks();
    const uint64_t start_tsc = cpu_read_tsc();

    while (pit_ticks() - start_tick < TIMER_SELF_TEST_TICKS) {
        if (cpu_read_tsc() - start_tsc > TIMER_SELF_TEST_TSC_LIMIT) {
            panic("timer self-test: the timer interrupts stopped or never started");
        }
        cpu_pause();
    }
    console_write("[pit] self-test: 10 ticks received with interrupts enabled\n");
}

/* Bytes on the serial port wake whoever waits for input (kernel/sched/waitq.h),
 * instead of being found by polling every tick. */
#define SERIAL_IRQ 4
static void serial_irq(struct interrupt_frame *frame)
{
    (void)frame;
    wait_wake_all(&input_wait);
}

static void init_serial_input(void)
{
    if (!uart16550_is_ready()) {
        return;
    }
    irq_register(SERIAL_IRQ, serial_irq);
    uart16550_enable_receive_interrupt();
    console_write("[serial] COM1 input on IRQ 4\n");
}

/*
 * Set up the PS/2 keyboard on IRQ 1. A machine without one still boots: the
 * reason is logged and the kernel goes on without keyboard input.
 */
static bool init_keyboard(void)
{
    const enum i8042_result result = keyboard_init();
    if (result != I8042_OK) {
        console_write("[kbd] not available: ");
        console_write(i8042_result_name(result));
        console_write("\n");
        return false;
    }
    if (pic_read_masks() != 0xfffc) {
        panic("IRQ 0 and 1 are not the only unmasked PIC lines");
    }
    console_write("[kbd] PS/2 keyboard on IRQ 1: scanning enabled, scancode set 1, US layout\n");
    return true;
}

/* Find the PCI devices and list them in the boot log. */
static const char *kernel_cmdline = "";
/* Copied from Limine's response, which is in memory that gets reused. */
static uint64_t rsdp_address;

/* The machine's IOMMU, if it has one: on, unless iommu=off is on the command
 * line. Before the drivers, so that no device runs without it. */
static void init_iommu(void)
{
    uint32_t length;
    uint8_t *dmar = acpi_copy_table(rsdp_address, "DMAR", &length);
    if (dmar == NULL) {
        return;
    }
    if (cmdline_value_equals(kernel_cmdline, "iommu", "off")) {
        console_write("[iommu] iommu=off: devices can reach all memory\n");
    } else {
        iommu_init(dmar, length);
    }
    kfree(dmar);
}

static void init_pci(void)
{
    char number[FORMAT_DEC_U64_BUFFER_SIZE];
    char line[PCI_DESCRIPTION_SIZE];

    const size_t found = pci_scan();
    console_write("[pci] ");
    format_dec_u64(number, sizeof number, found);
    console_write(number);
    console_write(found == 1 ? " function found\n" : " functions found\n");
    for (size_t i = 0; i < pci_function_count(); i++) {
        pci_describe(pci_function_at(i), line, sizeof line);
        console_write("[pci]   ");
        console_write(line);
        console_write("\n");
    }
    if (found > pci_function_count()) {
        console_write("[pci]   (only the first 64 are listed)\n");
    }

    init_iommu();
    /* In this order: of two disks, or two network cards, the first is used. */
    static const struct pci_driver *const drivers[] = {&ahci_driver, &nvme_driver, &e1000_driver,
                                                       &virtio_net_driver, &xhci_driver};
    pci_attach_drivers(drivers, sizeof drivers / sizeof drivers[0]);
    iommu_self_test();
    if (nic_driver()[0] == '\0') {
        console_write("[net] no supported network card\n");
    }
}

/* Sleep forever, waking only for interrupts (the timer keeps ticking). */
__attribute__((noreturn)) static void idle_forever(void)
{
    for (;;) {
        cpu_disable_interrupts();
        cpu_enable_interrupts_and_wait();
    }
}

/* The command line copy, for the code that runs on the kernel stack. */

/*
 * The rest of boot, on the kernel's own stack. Nothing below may use the
 * bootloader's stack, which is in bootloader-reclaimable memory.
 */
/* The LAPIC timer's rate, as measured against the PIT. */
static void report_lapic_timer(uint64_t counts_per_second)
{
    if (counts_per_second == 0) {
        console_write("[lapic] timer: not calibrated, the PIT did not tick\n");
        return;
    }
    char number[FORMAT_DEC_U64_BUFFER_SIZE];
    format_dec_u64(number, sizeof number, counts_per_second / 1000);
    console_write("[lapic] timer: ");
    console_write(number);
    console_write(" kHz (bus clock / 16), measured over 100 ms of PIT ticks\n");
}

static void lapic_timer_irq(struct interrupt_frame *frame)
{
    (void)frame;
    /* Every CPU running threads ticks; only the boot CPU's tick is the
     * system's clock. */
    if (smp_cpu_index() == 0) {
        pit_count_tick();
    } else {
        sched_tick();
    }
}

/* The LAPIC timer takes over the system's tick from the PIT, at the same
 * period, unless lapictimer=off is on the command line. */
static uint32_t use_lapic_timer(uint64_t counts_per_second)
{
    if (counts_per_second == 0) {
        return 0; /* not calibrated: reported already */
    }
    if (cmdline_value_equals(kernel_cmdline, "lapictimer", "off")) {
        console_write("[lapic] lapictimer=off: the PIT keeps the tick\n");
        return 0;
    }
    const uint64_t count = counts_per_second * pit_tick_length_ns() / 1000000000ull;
    if (count == 0 || count > UINT32_MAX) {
        console_write("[lapic] timer rate out of range: the PIT keeps the tick\n");
        return 0;
    }
    irq_register(IDT_IRQ_LAPIC_TIMER, lapic_timer_irq);
    /* Interrupts off: no tick is counted twice, or lost, in between. */
    const bool enabled = cpu_interrupts_save();
    pit_stop_interrupts();
    lapic_timer_start_periodic(IDT_IRQ_BASE + IDT_IRQ_LAPIC_TIMER, (uint32_t)count);
    cpu_interrupts_restore(enabled);
    char number[FORMAT_DEC_U64_BUFFER_SIZE];
    format_dec_u64(number, sizeof number, count);
    console_write("[lapic] timer drives the clock and the scheduler: ");
    console_write(number);
    console_write(" counts a tick; PIT IRQ masked\n");
    return (uint32_t)count;
}

/* The count each AP's LAPIC timer starts with: the boot CPU's. */
static uint32_t ap_timer_count;

/* On an AP (smp_run()): tick, then run threads from now on. */
static void ap_run_threads(void *argument)
{
    (void)argument;
    lapic_timer_start_periodic(IDT_IRQ_BASE + IDT_IRQ_LAPIC_TIMER, ap_timer_count);
    sched_run_this_cpu();
}

/* Every CPU online runs threads, if each can have a tick of its own (the
 * LAPIC timer); else they stay idle and threads run on the boot CPU. */
/* smpstress=SEED:ROUNDS (default 1:150) runs sched_smp_stress(). */
static uint64_t parse_decimal(const char **text, const char *end)
{
    uint64_t value = 0;
    for (; *text < end && **text >= '0' && **text <= '9'; (*text)++) {
        value = value * 10 + (uint64_t)(**text - '0');
    }
    return value;
}

static void smp_stress_requested(void)
{
    uint64_t seed = 1;
    uint64_t rounds = 150;
    const char *value;
    size_t length;
    if (cmdline_find(kernel_cmdline, "smpstress", &value, &length)) {
        const char *end = value + length;
        seed = parse_decimal(&value, end);
        if (value < end && *value == ':') {
            value++;
            rounds = parse_decimal(&value, end);
        }
    }
    sched_smp_stress(seed, rounds > 100000 ? 100000 : (unsigned int)rounds);
    waitq_self_test(seed);
    pipe_race_test(seed);
}

static void start_threads_on_other_cpus(uint32_t timer_count)
{
    const unsigned int online = smp_cpu_count();
    if (online <= 1) {
        return;
    }
    if (timer_count == 0) {
        console_write("[sched] threads stay on the boot CPU: the others have no timer\n");
        return;
    }
    ap_timer_count = timer_count;
    for (unsigned int i = 1; i < SMP_CPU_MAX; i++) {
        if (smp_cpus[i].online != 0 && !smp_run(i, ap_run_threads, NULL)) {
            panic("sched: a CPU could not be sent to run threads");
        }
    }
    const uint64_t deadline = pit_ticks() + 100;
    while (sched_active_cpus() < online && pit_ticks() < deadline) {
        sched_sleep(1);
    }
    if (sched_active_cpus() < online) {
        panic("sched: a CPU did not start running threads within 1 s");
    }
    char number[FORMAT_DEC_U64_BUFFER_SIZE];
    format_dec_u64(number, sizeof number, online);
    console_write("[sched] threads run on ");
    console_write(number);
    console_write(" CPUs, each with its own LAPIC timer tick\n");
}

__attribute__((noreturn)) static void kmain_on_kernel_stack(void)
{
    const uint64_t rsp = cpu_read_rsp();
    if (rsp <= VMM_BOOT_STACK_BOTTOM || rsp > VMM_BOOT_STACK_TOP) {
        panic("not running on the kernel stack after the switch");
    }
    char hex[FORMAT_HEX_U64_BUFFER_SIZE];
    format_hex_u64(hex, sizeof hex, VMM_BOOT_STACK_BOTTOM, 16);
    console_write("[vmm] running on the kernel stack ");
    console_write(hex);
    format_hex_u64(hex, sizeof hex, VMM_BOOT_STACK_TOP, 16);
    console_write("-");
    console_write(hex);
    console_write(", guard page below\n");

    /* Nothing uses Limine's memory any more: no response is read once it is
     * reclaimed below. */
    const struct limine_executable_file_response *kernel_file = executable_file_request.response;
    boot_files_capture(kernel_file != NULL ? kernel_file->executable_file : NULL,
                       module_request.response);
    if (rsdp_request.response != NULL) {
        rsdp_address = (uint64_t)(uintptr_t)rsdp_request.response->address;
    }
    /* The parked CPUs run from bootloader memory: start them first. */
    init_lapic();
    if (smp_start(mp_request.response)) {
        pmm_reclaim_bootloader_memory(memmap_request.response);
    }

    init_timer();
    timer_self_test();
    sched_init("shell");
    sched_self_test();
    pipe_self_test();
    random_init();
    const bool have_keyboard = init_keyboard();
    init_serial_input();
    init_pci();
    net_init();
    const char *seconds;
    size_t seconds_length;
    if (cmdline_find(kernel_cmdline, "dhcplease", &seconds, &seconds_length)) {
        net_limit_lease((uint32_t)parse_decimal(&seconds, seconds + seconds_length));
    }
    net_dhcp();
    vfs_init();
    vfs_mount_disk();
    acpi_init(rsdp_address);
    /* The I/O APIC takes the IRQs over from the PICs, which stay as the
     * fallback: without one, or with ioapic=off on the command line. */
    if (cmdline_value_equals(kernel_cmdline, "ioapic", "off")) {
        console_write("[irq] ioapic=off: interrupts stay on the PICs\n");
    } else if (irq_use_ioapic(acpi_madt())) {
        console_write("[irq] interrupts through the I/O APIC; PICs masked\n");
    } else {
        console_write("[irq] no usable I/O APIC: interrupts stay on the PICs\n");
    }
    const uint64_t lapic_rate = lapic_timer_calibrate(10);
    report_lapic_timer(lapic_rate);
    const uint32_t timer_count = use_lapic_timer(lapic_rate);
    smp_self_test(); /* before other threads allocate: it counts the heap */
    start_threads_on_other_cpus(timer_count);
    sched_smp_self_test(); /* also counts the heap */
    smp_stress_requested();
    battery_init();
    net_start_receiver();
    ahci_use_interrupts();
    nvme_use_interrupts();
    xhci_start();

    /* Only with selftest=<case> on the command line; otherwise returns. */
    selftest_run_requested(kernel_cmdline);

    console_write("[boot] early initialization complete\n");
    if (have_keyboard || xhci_present()) {
        shell_run();
    }
    idle_forever();
}

/* Entry point. Must never return: the return address Limine pushed is 0. */
__attribute__((noreturn)) void kmain(void);

__attribute__((noreturn)) void kmain(void)
{
    /* Before any protected function that will return: kmain never does. */
    __stack_chk_guard = random_u64() & ~(uintptr_t)0xff;

    /*
     * Serial first: it needs nothing from the bootloader, so even a protocol
     * mismatch below can still be reported. If the UART is absent the write
     * calls are harmless no-ops.
     */
    uart16550_init();

    console_write("\n" AUREON_NAME " " AUREON_VERSION_STRING "\n");

    if (!LIMINE_BASE_REVISION_SUPPORTED(limine_base_revision)) {
        panic("bootloader does not support Limine base revision " BASE_REVISION_STR);
    }
    console_write("[boot] Limine base revision " BASE_REVISION_STR " accepted\n");

    const char *cmdline = boot_cmdline();
    log_cmdline(cmdline);

    init_gdt();
    init_tss();
    init_idt();
    init_pic();
    idt_self_test();
    init_memory_info();
    pmm_self_test();
    init_virtual_memory();
    init_framebuffer();

    kernel_cmdline = cmdline;
    cpu_switch_stack(vmm_map_stack(VMM_BOOT_STACK_SLOT, VMM_BOOT_STACK_PAGES),
                     kmain_on_kernel_stack);
}
