/*
 * kernel/shell.c - A minimal interactive shell. See shell.h.
 */
#include "kernel/shell.h"

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/cpuid.h"
#include "arch/x86_64/cpuid_decode.h"
#include "arch/x86_64/irq.h"
#include "drivers/input/keyboard.h"
#include "drivers/pci/pci.h"
#include "drivers/rtc/rtc.h"
#include "drivers/timer/pit.h"
#include "drivers/video/fb_console.h"
#include "drivers/video/framebuffer.h"
#include "kernel/console.h"
#include "kernel/power.h"
#include "kernel/version.h"
#include "lib/args.h"
#include "lib/format.h"
#include "lib/key_codes.h"
#include "lib/line_editor.h"
#include "lib/string.h"
#include "mm/kheap.h"
#include "mm/pmm.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PROMPT "aureon> "

struct command {
    const char *name;
    const char *usage; /* arguments, for help; "" if none */
    const char *summary;
    size_t max_args; /* not counting the command name */
    void (*run)(size_t argc, char **argv);
};

static void write_dec(uint64_t value)
{
    char number[FORMAT_DEC_U64_BUFFER_SIZE];
    format_dec_u64(number, sizeof number, value);
    console_write(number);
}

/* Write `value` with exactly `digits` digits, padded with leading zeros. */
static void write_dec_padded(uint64_t value, unsigned int digits)
{
    char number[FORMAT_DEC_U64_BUFFER_SIZE];
    const size_t length = format_dec_u64(number, sizeof number, value);
    for (size_t i = length; i < digits; i++) {
        console_putc('0');
    }
    console_write(number);
}

/* Kept for the whole session, so the history lasts. */
static struct line_editor editor;

static void command_help(size_t argc, char **argv);

static void command_echo(size_t argc, char **argv)
{
    for (size_t i = 1; i < argc; i++) {
        if (i > 1) {
            console_putc(' ');
        }
        console_write(argv[i]);
    }
    console_putc('\n');
}

static void command_version(size_t argc, char **argv)
{
    (void)argc;
    (void)argv;
    console_write(AUREON_NAME " " AUREON_VERSION_STRING "\n");
}

static void command_uptime(size_t argc, char **argv)
{
    (void)argc;
    (void)argv;
    const uint64_t ticks = pit_ticks();
    const uint64_t nanoseconds = ticks * pit_tick_length_ns();
    const uint64_t hundredths = nanoseconds / 10000000u;

    console_write("up ");
    write_dec(hundredths / 100);
    console_putc('.');
    write_dec_padded(hundredths % 100, 2);
    console_write(" s (");
    write_dec(ticks);
    console_write(" timer ticks)\n");
}

static void command_mem(size_t argc, char **argv)
{
    (void)argc;
    (void)argv;
    const uint64_t page_kib = 4;
    const struct kheap_stats heap = kheap_stats();

    console_write("physical: ");
    write_dec(pmm_free_page_count() * page_kib);
    console_write(" KiB free of ");
    write_dec(pmm_tracked_page_count() * page_kib);
    console_write(" KiB tracked\n");
    console_write("heap: ");
    write_dec(heap.allocation_count);
    console_write(" allocations, ");
    write_dec(heap.used_bytes);
    console_write(" bytes used of ");
    write_dec(heap.chunk_bytes / 1024);
    console_write(" KiB\n");
}

static void command_stats(size_t argc, char **argv)
{
    (void)argc;
    (void)argv;
    console_write("timer ticks: ");
    write_dec(pit_ticks());
    console_write("\nkey events: ");
    write_dec(keyboard_event_count());
    console_write("\nkeys dropped: ");
    write_dec(keyboard_dropped_count());
    console_write("\nspurious IRQs: ");
    write_dec(irq_spurious_count());
    console_putc('\n');
}

static void command_pci(size_t argc, char **argv)
{
    (void)argc;
    (void)argv;
    char line[PCI_DESCRIPTION_SIZE];
    for (size_t i = 0; i < pci_function_count(); i++) {
        pci_describe(pci_function_at(i), line, sizeof line);
        console_write(line);
        console_putc('\n');
    }
}

static void command_date(size_t argc, char **argv)
{
    (void)argc;
    (void)argv;
    struct rtc_date date;
    if (rtc_read(&date) != 0) {
        console_write("the clock holds no valid date\n");
        return;
    }
    char text[RTC_DATE_TEXT_SIZE];
    rtc_format(&date, text);
    console_write(text);
    console_write(" (CMOS clock)\n");
}

/* The CPU's brand string, if it has one. */
static bool read_brand(char brand[CPUID_BRAND_SIZE])
{
    if (cpuid(0x80000000u).eax < 0x80000004u) {
        return false;
    }
    uint32_t registers[12];
    for (uint32_t i = 0; i < 3; i++) {
        const struct cpuid_result r = cpuid(0x80000002u + i);
        registers[4 * i] = r.eax;
        registers[4 * i + 1] = r.ebx;
        registers[4 * i + 2] = r.ecx;
        registers[4 * i + 3] = r.edx;
    }
    cpuid_brand(registers, brand);
    return true;
}

static void command_about(size_t argc, char **argv)
{
    (void)argc;
    (void)argv;
    console_write(AUREON_NAME " " AUREON_VERSION_STRING ", a 64-bit hobby operating system\n");
    console_write("  kernel   C17 and NASM, booted by Limine through UEFI\n");
    char brand[CPUID_BRAND_SIZE];
    if (read_brand(brand)) {
        console_write("  cpu      ");
        console_write(brand);
        console_putc('\n');
    }
    console_write("  memory   ");
    write_dec(pmm_tracked_page_count() * 4 / 1024);
    console_write(" MiB tracked, ");
    write_dec(pmm_free_page_count() * 4 / 1024);
    console_write(" MiB free\n");
    const struct framebuffer_info *fb = framebuffer_get();
    if (fb != NULL && fb_console_ready()) {
        console_write("  screen   ");
        write_dec(fb->width);
        console_putc('x');
        write_dec(fb->height);
        console_write(", text console of ");
        write_dec(fb_console_columns());
        console_putc('x');
        write_dec(fb_console_rows());
        console_write(" cells\n");
    }
    console_write("  devices  ");
    write_dec(pci_function_count());
    console_write(" PCI functions\n");
    console_write("  uptime   ");
    write_dec(pit_ticks() * pit_tick_length_ns() / 1000000000u);
    console_write(" s\n");
}

static void command_shutdown(size_t argc, char **argv)
{
    (void)argc;
    (void)argv;
    console_write("[power] powering off\n");
    power_off();
}

static void command_reboot(size_t argc, char **argv)
{
    (void)argc;
    (void)argv;
    console_write("[power] restarting\n");
    power_restart();
}

static void command_cpu(size_t argc, char **argv)
{
    (void)argc;
    (void)argv;
    const struct cpuid_result leaf0 = cpuid(0);
    char vendor[CPUID_VENDOR_SIZE];
    cpuid_vendor(leaf0.ebx, leaf0.edx, leaf0.ecx, vendor);
    console_write("vendor    ");
    console_write(vendor);
    console_putc('\n');

    char brand[CPUID_BRAND_SIZE];
    if (read_brand(brand)) {
        console_write("model     ");
        console_write(brand);
        console_putc('\n');
    }
    if (leaf0.eax >= 1) {
        const struct cpuid_result leaf1 = cpuid(1);
        const struct cpuid_signature signature = cpuid_decode_signature(leaf1.eax);
        console_write("family    ");
        write_dec(signature.family);
        console_write(", model ");
        write_dec(signature.model);
        console_write(", stepping ");
        write_dec(signature.stepping);
        console_putc('\n');
        char features[160];
        cpuid_features(leaf1.edx, leaf1.ecx, features, sizeof features);
        console_write("features  ");
        console_write(features);
        console_putc('\n');
    }
}

static void command_history(size_t argc, char **argv)
{
    (void)argc;
    (void)argv;
    const size_t count = line_editor_history_count(&editor);
    for (size_t age = count; age >= 1; age--) {
        const size_t number = count - age + 1;
        console_write(number < 10 ? "   " : "  ");
        write_dec(number);
        console_write("  ");
        console_write(line_editor_history(&editor, age));
        console_putc('\n');
    }
}

static void command_clear(size_t argc, char **argv)
{
    (void)argc;
    (void)argv;
    console_clear();
}

static const struct command commands[] = {
    {"help", "", "list the commands", 0, command_help},
    {"echo", "[text ...]", "print the arguments", SHELL_ARGS_MAX, command_echo},
    {"version", "", "print the kernel version", 0, command_version},
    {"uptime", "", "time since the timer started", 0, command_uptime},
    {"mem", "", "physical memory and heap use", 0, command_mem},
    {"stats", "", "interrupt and keyboard counters", 0, command_stats},
    {"pci", "", "list the PCI devices found at boot", 0, command_pci},
    {"cpu", "", "the processor: vendor, model, features", 0, command_cpu},
    {"date", "", "the date and time from the CMOS clock", 0, command_date},
    {"history", "", "the lines typed so far", 0, command_history},
    {"clear", "", "clear the screen", 0, command_clear},
    {"about", "", "about this system", 0, command_about},
    {"reboot", "", "restart the computer", 0, command_reboot},
    {"shutdown", "", "power the computer off", 0, command_shutdown},
};

#define COMMAND_COUNT (sizeof commands / sizeof commands[0])

/* Width of the "name usage" column in help. */
#define HELP_COLUMN 18

static void command_help(size_t argc, char **argv)
{
    (void)argc;
    (void)argv;
    for (size_t i = 0; i < COMMAND_COUNT; i++) {
        size_t width = 2;
        console_write("  ");
        console_write(commands[i].name);
        width += strlen(commands[i].name);
        if (commands[i].usage[0] != '\0') {
            console_putc(' ');
            console_write(commands[i].usage);
            width += 1 + strlen(commands[i].usage);
        }
        do {
            console_putc(' ');
            width++;
        } while (width < HELP_COLUMN);
        console_write(commands[i].summary);
        console_putc('\n');
    }
}

static const struct command *find_command(const char *name)
{
    for (size_t i = 0; i < COMMAND_COUNT; i++) {
        if (strcmp(commands[i].name, name) == 0) {
            return &commands[i];
        }
    }
    return NULL;
}

void shell_execute(char *line)
{
    char *argv[SHELL_ARGS_MAX + 1];
    size_t argc;

    const enum args_result result = args_split(line, argv, SHELL_ARGS_MAX + 1, &argc);
    if (result != ARGS_OK) {
        console_write("error: ");
        console_write(args_result_name(result));
        console_putc('\n');
        return;
    }
    if (argc == 0) {
        return;
    }
    const struct command *command = find_command(argv[0]);
    if (command == NULL) {
        console_write("unknown command: ");
        console_write(argv[0]);
        console_write(" (type 'help' for a list)\n");
        return;
    }
    if (argc - 1 > command->max_args) {
        console_write(command->name);
        console_write(": too many arguments\n");
        return;
    }
    command->run(argc, argv);
}

/* Wait for the next typed character, sleeping with interrupts enabled. */
/* Show the date and time at the right of the title bar, once a second. */
static void update_clock(void)
{
    static uint64_t shown_second = UINT64_MAX;
    const uint64_t second = pit_ticks() * pit_tick_length_ns() / 1000000000u;
    if (second == shown_second) {
        return;
    }
    shown_second = second;
    struct rtc_date date;
    if (rtc_read(&date) == 0) {
        char text[RTC_DATE_TEXT_SIZE];
        rtc_format(&date, text);
        fb_console_set_title(NULL, text);
    }
}

static char wait_for_char(void)
{
    for (;;) {
        update_clock();
        char c;
        /* Check with interrupts off, so a key cannot arrive between the
         * check and the HLT and be left waiting. */
        cpu_disable_interrupts();
        if (keyboard_read_char(&c)) {
            cpu_enable_interrupts();
            return c;
        }
        cpu_enable_interrupts_and_wait();
    }
}

/* The line editor's output goes to the console. */
static void editor_putc(void *context, char c)
{
    (void)context;
    console_putc(c);
}

/* The command names, for Tab completion. */
static const char *command_names[COMMAND_COUNT];

/* Draw the prompt in its color; also the editor's redraws of it. */
static void color_prompt(void *context, bool prompt)
{
    (void)context;
    console_set_prompt(prompt);
}

void shell_run(void)
{
    char line[LINE_EDITOR_MAX + 1];

    line_editor_init(&editor, editor_putc, NULL);
    for (size_t i = 0; i < COMMAND_COUNT; i++) {
        command_names[i] = commands[i].name;
    }
    line_editor_set_words(&editor, command_names, COMMAND_COUNT);
    line_editor_set_prompt_hook(&editor, color_prompt);
    console_write("[shell] " AUREON_NAME " shell; type 'help' for commands\n");
    for (;;) {
        console_set_prompt(true);
        console_write(PROMPT);
        console_set_prompt(false);
        line_editor_start(&editor, PROMPT);
        enum line_editor_result result;
        do {
            const uint8_t key = (uint8_t)wait_for_char();
            if (key == KEY_CODE_PAGE_UP || key == KEY_CODE_PAGE_DOWN) {
                /* Half a screen at a time, so some lines stay in view. */
                const int32_t half = (int32_t)(fb_console_rows() / 2);
                console_scroll_view(key == KEY_CODE_PAGE_UP ? half : -half);
                result = LINE_EDITOR_EDITING;
                continue;
            }
            result = line_editor_key(&editor, key);
        } while (result == LINE_EDITOR_EDITING);
        if (result == LINE_EDITOR_DONE) {
            /* shell_execute() splits the line in place: give it a copy. */
            const char *typed = line_editor_line(&editor);
            size_t i = 0;
            for (; typed[i] != '\0'; i++) {
                line[i] = typed[i];
            }
            line[i] = '\0';
            shell_execute(line);
        }
    }
}
