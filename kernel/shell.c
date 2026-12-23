/*
 * kernel/shell.c - A minimal interactive shell. See shell.h.
 */
#include "kernel/shell.h"
#include "kernel/block.h"

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/cpuid.h"
#include "arch/x86_64/cpuid_decode.h"
#include "arch/x86_64/io.h"
#include "arch/x86_64/irq.h"
#include "drivers/input/keyboard.h"
#include "drivers/input/mouse.h"
#include "drivers/net/nic.h"
#include "drivers/pci/pci.h"
#include "drivers/rtc/rtc.h"
#include "drivers/serial/uart16550.h"
#include "drivers/storage/ahci.h"
#include "drivers/timer/pit.h"
#include "drivers/video/fb_console.h"
#include "drivers/video/font.h"
#include "drivers/video/framebuffer.h"
#include "kernel/battery.h"
#include "kernel/boot_files.h"
#include "kernel/console.h"
#include "kernel/desktop.h"
#include "kernel/edit.h"
#include "kernel/net.h"
#include "kernel/power.h"
#include "kernel/process.h"
#include "kernel/procfs.h"
#include "kernel/programs.h"
#include "kernel/sched.h"
#include "kernel/tcp.h"
#include "kernel/users.h"
#include "kernel/version.h"
#include "kernel/vfs.h"
#include "kernel/waitq.h"
#include "lib/args.h"
#include "lib/base64.h"
#include "lib/calendar.h"
#include "lib/crc32.h"
#include "lib/diff.h"
#include "lib/dns.h"
#include "lib/expand.h"
#include "lib/expr.h"
#include "lib/format.h"
#include "lib/glob.h"
#include "lib/http.h"
#include "lib/key_codes.h"
#include "lib/line_editor.h"
#include "lib/path.h"
#include "lib/ramfs.h"
#include "lib/sha256.h"
#include "lib/string.h"
#include "lib/term_input.h"
#include "lib/text_tools.h"
#include "lib/timezone.h"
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
    bool background; /* safe to run in its own thread, with a trailing & */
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

/* False (reported) for anyone but root. */
static bool need_root(const char *name)
{
    if (sched_current_uid() == 0) {
        return true;
    }
    console_write(name);
    console_write(": only root may do that\n");
    return false;
}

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
        const struct pci_driver *driver = pci_driver_of(pci_function_at(i));
        if (driver != NULL) {
            console_write(" (");
            console_write(driver->name);
            console_putc(')');
        }
        console_putc('\n');
    }
}

/* The time zone for the clock, which keeps UTC; kept on the disk. */
#define TIMEZONE_PATH "/disk/timezone"
static struct time_zone zone;

/* The local time; false if the clock holds no valid date. */
static bool read_local_time(struct rtc_date *date, const char **abbreviation)
{
    struct rtc_date utc;
    if (rtc_read(&utc) != 0) {
        return false;
    }
    timezone_local(&zone, &utc, date, abbreviation);
    return true;
}

/* "UTC+2", "UTC-5:30", "UTC". */
static void write_offset(int minutes)
{
    console_write("UTC");
    if (minutes == 0) {
        return;
    }
    console_putc(minutes < 0 ? '-' : '+');
    const unsigned int m = (unsigned int)(minutes < 0 ? -minutes : minutes);
    write_dec(m / 60);
    if (m % 60 != 0) {
        console_putc(':');
        write_dec_padded(m % 60, 2);
    }
}

static void command_date(size_t argc, char **argv)
{
    (void)argc;
    (void)argv;
    struct rtc_date date;
    const char *abbreviation;
    if (!read_local_time(&date, &abbreviation)) {
        console_write("the clock holds no valid date\n");
        return;
    }
    char text[RTC_DATE_TEXT_SIZE];
    rtc_format(&date, text);
    console_write(text);
    console_putc(' ');
    console_write(abbreviation);
    console_putc('\n');
}

/* The zone saved on the disk, if there is one. */
static void load_timezone(void)
{
    zone = timezone_default();
    void *data;
    size_t size;
    if (vfs_read_all(TIMEZONE_PATH, &data, &size) != VFS_OK) {
        return;
    }
    char text[24];
    size_t n = 0;
    for (const char *c = data; n < size && n + 1 < sizeof text && c[n] > ' '; n++) {
        text[n] = c[n];
    }
    text[n] = '\0';
    kfree(data);
    struct time_zone saved;
    if (timezone_parse(text, &saved)) {
        zone = saved;
    }
}

/* timezone [zone]: show the time zone, or change it. */
static void command_timezone(size_t argc, char **argv)
{
    if (argc > 1) {
        if (!need_root(argv[0])) {
            return;
        }
        struct time_zone chosen;
        if (!timezone_parse(argv[1], &chosen)) {
            console_write("timezone: unknown zone ");
            console_write(argv[1]);
            console_write(" (try sofia, london, berlin, utc, or an offset like +2 or -5:30)\n");
            return;
        }
        zone = chosen;
        char line[sizeof zone.name + 1];
        const size_t length = strlen(zone.name);
        memcpy(line, zone.name, length);
        line[length] = '\n';
        const bool saved = vfs_write(TIMEZONE_PATH, line, length + 1, false) == VFS_OK;
        console_write(saved ? "timezone: saved on the disk\n"
                            : "timezone: set (no disk to keep it on)\n");
    }
    struct rtc_date date, utc;
    const char *abbreviation;
    console_write("time zone: ");
    console_write(zone.name);
    console_write(" (");
    console_write(zone.standard);
    console_write(", ");
    write_offset(zone.offset_minutes);
    if (zone.eu_summer_time) {
        console_write("; ");
        console_write(zone.summer);
        console_write(", ");
        write_offset(zone.offset_minutes + 60);
        console_write(" in summer");
    }
    console_write(")\n");
    if (rtc_read(&utc) == 0 && read_local_time(&date, &abbreviation)) {
        char text[RTC_DATE_TEXT_SIZE];
        rtc_format(&date, text);
        console_write("local time: ");
        console_write(text);
        console_putc(' ');
        console_write(abbreviation);
        rtc_format(&utc, text);
        console_write("\nUTC:        ");
        console_write(text);
        console_putc('\n');
    }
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

/* battery: the charge, from ACPI (kernel/battery.c). */
static void command_battery(size_t argc, char **argv)
{
    (void)argc;
    (void)argv;
    struct battery_state b;
    battery_refresh(&b);
    char name[64];
    if (!battery_name(name, sizeof name)) {
        console_write("no battery found");
    } else if (!b.present) {
        console_write(name);
        console_write(": no battery in the bay");
    } else {
        char percent[8];
        format_dec_u64(percent, sizeof percent, b.percent);
        console_write(name);
        console_write(": ");
        console_write(percent);
        console_write(b.charging ? "%, charging" : "%");
    }
    console_write(b.on_ac ? ", on AC power\n" : ", on battery power\n");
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

/* The shell's current directory: a canonical path (see lib/path.h). */
static char cwd[PATH_MAX_LENGTH + 1] = "/";

const char *shell_cwd(void)
{
    return cwd;
}

/* "name: path: reason" */
static void fs_error(const char *name, const char *path, enum vfs_error error)
{
    console_write(name);
    console_write(": ");
    console_write(path);
    console_write(": ");
    console_write(vfs_error_name(error));
    console_putc('\n');
}

/* What `typed` names, from the current directory. False (reported) if too
 * long. */
static bool resolve(const char *name, const char *typed, char out[PATH_MAX_LENGTH + 1])
{
    if (path_resolve(cwd, typed, out, PATH_MAX_LENGTH + 1)) {
        return true;
    }
    console_write(name);
    console_write(": ");
    console_write(typed);
    console_write(": path too long\n");
    return false;
}

static bool need_args(size_t argc, size_t at_least, const char *name, const char *usage)
{
    if (argc - 1 >= at_least) {
        return true;
    }
    console_write("usage: ");
    console_write(name);
    console_putc(' ');
    console_write(usage);
    console_putc('\n');
    return false;
}

static void command_pwd(size_t argc, char **argv)
{
    (void)argc;
    (void)argv;
    console_write(cwd);
    console_putc('\n');
}

static void command_cd(size_t argc, char **argv)
{
    char path[PATH_MAX_LENGTH + 1];
    const char *typed = argc > 1 ? argv[1] : "/";
    if (!resolve(argv[0], typed, path)) {
        return;
    }
    struct vfs_stat st;
    enum vfs_error error = vfs_stat(path, &st);
    if (error == VFS_OK) {
        error = st.directory ? vfs_access(path, VFS_SEARCH) : VFS_NOT_DIRECTORY;
    }
    if (error != VFS_OK) {
        fs_error(argv[0], typed, error);
        return;
    }
    for (size_t i = 0; i <= PATH_MAX_LENGTH; i++) {
        cwd[i] = path[i];
        if (path[i] == '\0') {
            break;
        }
    }
}

/* One entry: directories end in '/', files show their size. */
/* ANSI colors for the shell's output (kernel/console.c draws them). */
#define COLOR_RESET   "\x1b[0m"
#define COLOR_DIR     "\x1b[94m" /* bright blue */
#define COLOR_PROGRAM "\x1b[92m" /* bright green */
#define COLOR_LIVE    "\x1b[96m" /* bright cyan: /proc */
#define COLOR_NAME    "\x1b[93m" /* bright yellow: help's command names */
#define COLOR_DIM     "\x1b[90m" /* gray */

/* A listing's line; `context` is the color for files (a COLOR_), or NULL. */
static void list_entry(void *context, const char *name, bool directory, uint64_t size)
{
    const char *file_color = context;
    console_write(directory ? COLOR_DIR : file_color != NULL ? file_color : "");
    console_write(name);
    size_t width = strlen(name);
    if (directory) {
        console_write("/" COLOR_RESET "\n");
        return;
    }
    if (file_color != NULL) {
        console_write(COLOR_RESET);
    }
    do {
        console_putc(' ');
        width++;
    } while (width < RAMFS_NAME_MAX + 2);
    write_dec(size);
    console_write(size == 1 ? " byte\n" : " bytes\n");
}

/* "drwxr-xr-x  alice           1234  name": the permissions, the owner, the
 * size. A sticky directory ends in 't'. */
static void write_details(const char *name, const struct vfs_stat *st)
{
    console_putc(st->directory ? 'd' : '-');
    for (int bit = 8; bit >= 0; bit--) {
        const bool sticky = bit == 0 && (st->mode & VFS_STICKY) != 0;
        console_putc(sticky ? 't' : (st->mode >> bit & 1) != 0 ? "xwr"[bit % 3] : '-');
    }
    char owner[ACCOUNT_NAME_MAX + 1], size[FORMAT_DEC_U64_BUFFER_SIZE];
    users_name(st->uid, owner);
    format_dec_u64(size, sizeof size, st->size);
    console_write("  ");
    console_write(owner);
    for (size_t i = strlen(owner); i < ACCOUNT_NAME_MAX; i++) {
        console_putc(' ');
    }
    for (size_t i = strlen(size); i < 10; i++) {
        console_putc(' ');
    }
    console_write(size);
    console_write("  ");
    console_write(name);
    console_write(st->directory ? "/\n" : "\n");
}

/* The names in a directory, each with its NUL. */
#define NAMES_MAX 16384
struct names {
    char *text;
    size_t used;
    bool overflow;
};

static void add_name(void *context, const char *name, bool directory, uint64_t size)
{
    (void)directory;
    (void)size;
    struct names *n = context;
    const size_t length = strlen(name) + 1;
    if (n->used + length > NAMES_MAX) {
        n->overflow = true;
        return;
    }
    memcpy(n->text + n->used, name, length);
    n->used += length;
}

/* ls -l on a directory: the names first, as vfs_stat() cannot be called
 * while vfs_list() lists. */
static enum vfs_error list_details(const char *path)
{
    struct names names = {kmalloc(NAMES_MAX), 0, false};
    if (names.text == NULL) {
        return VFS_NO_MEMORY;
    }
    const enum vfs_error error = vfs_list(path, add_name, &names);
    for (size_t at = 0; error == VFS_OK && at < names.used; at += strlen(names.text + at) + 1) {
        const char *name = names.text + at;
        char full[PATH_MAX_LENGTH + 1];
        struct vfs_stat st;
        if (path_resolve(path, name, full, sizeof full) && vfs_stat(full, &st) == VFS_OK) {
            write_details(name, &st);
        } else {
            console_write("?  ");
            console_write(name);
            console_putc('\n');
        }
    }
    if (names.overflow) {
        console_write("ls: too many names to show them all\n");
    }
    kfree(names.text);
    return error;
}

static void command_ls(size_t argc, char **argv)
{
    char path[PATH_MAX_LENGTH + 1];
    const bool details = argc > 1 && strcmp(argv[1], "-l") == 0;
    if (argc > 2 && !details) {
        console_write("usage: ls [-l] [path]\n");
        return;
    }
    const char *typed = argc > (details ? 2u : 1u) ? argv[argc - 1] : ".";
    if (!resolve(argv[0], typed, path)) {
        return;
    }
    struct vfs_stat st;
    enum vfs_error error = vfs_stat(path, &st);
    if (error == VFS_OK && !st.directory) {
        /* A file: just its own line, under the name typed. */
        const char *name = typed;
        for (const char *c = typed; *c != '\0'; c++) {
            if (*c == '/' && c[1] != '\0') {
                name = c + 1;
            }
        }
        if (details) {
            write_details(name, &st);
        } else {
            list_entry(NULL, name, false, st.size);
        }
        return;
    }
    if (error == VFS_OK) {
        const char *color = strcmp(path, "/bin") == 0        ? COLOR_PROGRAM
                            : strcmp(path, PROCFS_PATH) == 0 ? COLOR_LIVE
                                                             : NULL;
        error = details ? list_details(path) : vfs_list(path, list_entry, (void *)color);
    }
    if (error != VFS_OK) {
        fs_error(argv[0], typed, error);
    }
}

/* Run `operation` on each argument's path, reporting failures. */
static void for_each_path(size_t argc, char **argv, enum vfs_error (*operation)(const char *path))
{
    for (size_t i = 1; i < argc; i++) {
        char path[PATH_MAX_LENGTH + 1];
        if (!resolve(argv[0], argv[i], path)) {
            continue;
        }
        const enum vfs_error error = operation(path);
        if (error != VFS_OK) {
            fs_error(argv[0], argv[i], error);
        }
    }
}

static enum vfs_error touch(const char *path)
{
    return vfs_write(path, NULL, 0, true);
}

static enum vfs_error remove_path(const char *path)
{
    return vfs_remove(path, cwd);
}

static void command_mkdir(size_t argc, char **argv)
{
    if (need_args(argc, 1, argv[0], "directory ...")) {
        for_each_path(argc, argv, vfs_mkdir);
    }
}

static void command_touch(size_t argc, char **argv)
{
    if (need_args(argc, 1, argv[0], "file ...")) {
        for_each_path(argc, argv, touch);
    }
}

static void command_rm(size_t argc, char **argv)
{
    if (need_args(argc, 1, argv[0], "path ...")) {
        for_each_path(argc, argv, remove_path);
    }
}

/* rmdir: like rm, but only for (empty) directories. */
static enum vfs_error remove_directory(const char *path)
{
    struct vfs_stat st;
    const enum vfs_error error = vfs_stat(path, &st);
    if (error != VFS_OK) {
        return error;
    }
    return st.directory ? vfs_remove(path, cwd) : VFS_NOT_DIRECTORY;
}

static void command_rmdir(size_t argc, char **argv)
{
    if (need_args(argc, 1, argv[0], "directory ...")) {
        for_each_path(argc, argv, remove_directory);
    }
}

/* Print text, NULs as spaces, ending with a newline if it lacks one. */
static void write_text(const char *text, size_t size)
{
    char chunk[129];
    size_t n = 0;
    for (size_t i = 0; i < size; i++) {
        chunk[n++] = text[i] == '\0' ? ' ' : text[i];
        if (n == sizeof chunk - 1 || i + 1 == size) {
            chunk[n] = '\0';
            console_write(chunk);
            n = 0;
        }
    }
    if (size > 0 && text[size - 1] != '\n') {
        console_putc('\n');
    }
}

static enum vfs_error cat(const char *path)
{
    void *data;
    size_t size;
    const enum vfs_error error = vfs_read_all(path, &data, &size);
    if (error != VFS_OK) {
        return error;
    }
    write_text(data, size);
    kfree(data);
    return VFS_OK;
}

static void command_cat(size_t argc, char **argv)
{
    if (need_args(argc, 1, argv[0], "file ...")) {
        for_each_path(argc, argv, cat);
    }
}

/* write and append: the words after the file name, joined by spaces, as a
 * line. */
static void write_words(size_t argc, char **argv, bool append)
{
    char path[PATH_MAX_LENGTH + 1];
    if (!need_args(argc, 1, argv[0], "file [text ...]") || !resolve(argv[0], argv[1], path)) {
        return;
    }
    char text[LINE_EDITOR_MAX + 2];
    size_t length = 0;
    for (size_t i = 2; i < argc; i++) {
        if (i > 2) {
            text[length++] = ' ';
        }
        for (const char *c = argv[i]; *c != '\0'; c++) {
            text[length++] = *c;
        }
    }
    if (argc > 2) {
        text[length++] = '\n';
    }
    const enum vfs_error error = vfs_write(path, text, length, append);
    if (error != VFS_OK) {
        fs_error(argv[0], argv[1], error);
    }
}

static void command_write(size_t argc, char **argv)
{
    write_words(argc, argv, false);
}

static void command_append(size_t argc, char **argv)
{
    write_words(argc, argv, true);
}

/* Copy a file (into a directory: under the same name); the source's
 * canonical path in `from`. False (reported) on failure. */
static bool copy_file(size_t argc, char **argv, char from[PATH_MAX_LENGTH + 1])
{
    char to[PATH_MAX_LENGTH + 1];
    if (!need_args(argc, 2, argv[0], "from to") || !resolve(argv[0], argv[1], from) ||
        !resolve(argv[0], argv[2], to)) {
        return false;
    }
    /* Into a directory: under the same name. */
    struct vfs_stat st;
    if (vfs_stat(to, &st) == VFS_OK && st.directory) {
        const char *name = from;
        for (const char *c = from; *c != '\0'; c++) {
            if (*c == '/') {
                name = c + 1;
            }
        }
        char inside[PATH_MAX_LENGTH + 1];
        if (!path_resolve(to, name, inside, sizeof inside)) {
            console_write(argv[0]);
            console_write(": path too long\n");
            return false;
        }
        for (size_t i = 0; i < sizeof to; i++) {
            to[i] = inside[i];
            if (inside[i] == '\0') {
                break;
            }
        }
    }
    void *data;
    size_t size;
    enum vfs_error error = vfs_read_all(from, &data, &size);
    if (error != VFS_OK) {
        fs_error(argv[0], argv[1], error);
        return false;
    }
    error = vfs_write(to, data, size, false);
    kfree(data);
    if (error != VFS_OK) {
        fs_error(argv[0], argv[2], error);
        return false;
    }
    return true;
}

static void command_cp(size_t argc, char **argv)
{
    char from[PATH_MAX_LENGTH + 1];
    copy_file(argc, argv, from);
}

/* mv: a copy, then the original removed (files only). */
static void command_mv(size_t argc, char **argv)
{
    char from[PATH_MAX_LENGTH + 1];
    struct vfs_stat st;
    if (argc > 2 && resolve(argv[0], argv[1], from) && vfs_stat(from, &st) == VFS_OK &&
        st.directory) {
        console_write("mv: ");
        console_write(argv[1]);
        console_write(": directories cannot be moved\n");
        return;
    }
    if (copy_file(argc, argv, from)) {
        const enum vfs_error error = vfs_remove(from, cwd);
        if (error != VFS_OK) {
            fs_error(argv[0], argv[1], error);
        }
    }
}

static bool parse_number(const char *text, uint64_t *value);

/* "-n 5" (or "-5") before the file, for head and tail; argv moves past
 * it. False (reported) if malformed. */
static bool line_count_option(size_t *argc, char ***argv, uint64_t *lines)
{
    char **a = *argv;
    *lines = 10;
    size_t skip = 0;
    if (*argc > 3 && strcmp(a[1], "-n") == 0) {
        if (!parse_number(a[2], lines)) {
            skip = (size_t)-1;
        } else {
            skip = 2;
        }
    } else if (*argc > 2 && a[1][0] == '-' && a[1][1] >= '0' && a[1][1] <= '9') {
        skip = parse_number(a[1] + 1, lines) ? 1 : (size_t)-1;
    }
    if (skip == (size_t)-1) {
        console_write(a[0]);
        console_write(": the line count must be a number\n");
        return false;
    }
    /* Keep argv[0], drop the option. */
    for (size_t i = 0; i < skip; i++) {
        a[i + 1] = a[0];
    }
    *argv = a + skip;
    *argc -= skip;
    return true;
}

static void head_or_tail(size_t argc, char **argv, bool tail)
{
    uint64_t lines;
    char path[PATH_MAX_LENGTH + 1];
    if (!line_count_option(&argc, &argv, &lines) ||
        !need_args(argc, 1, argv[0], "[-n lines] file") || !resolve(argv[0], argv[1], path)) {
        return;
    }
    void *data;
    size_t size;
    const enum vfs_error error = vfs_read_all(path, &data, &size);
    if (error != VFS_OK) {
        fs_error(argv[0], argv[1], error);
        return;
    }
    const char *text = data;
    if (tail) {
        const size_t start = text_tail(text, size, lines);
        write_text(text + start, size - start);
    } else {
        write_text(text, text_head(text, size, lines));
    }
    kfree(data);
}

static void command_head(size_t argc, char **argv)
{
    head_or_tail(argc, argv, false);
}

static void command_tail(size_t argc, char **argv)
{
    head_or_tail(argc, argv, true);
}

static void write_dec_width(uint64_t value, size_t width)
{
    char number[FORMAT_DEC_U64_BUFFER_SIZE];
    format_dec_u64(number, sizeof number, value);
    for (size_t n = strlen(number); n < width; n++) {
        console_putc(' ');
    }
    console_write(number);
}

static enum vfs_error word_count(const char *path)
{
    void *data;
    size_t size;
    const enum vfs_error error = vfs_read_all(path, &data, &size);
    if (error != VFS_OK) {
        return error;
    }
    const struct text_counts counts = text_count(data, size);
    kfree(data);
    write_dec_width(counts.lines, 7);
    write_dec_width(counts.words, 8);
    write_dec_width(counts.bytes, 8);
    console_putc(' ');
    console_write(path);
    console_putc('\n');
    return VFS_OK;
}

static void command_wc(size_t argc, char **argv)
{
    if (need_args(argc, 1, argv[0], "file ...")) {
        for_each_path(argc, argv, word_count);
    }
}

/*
 * Options like "-rn" before a command's file, from the letters in `known`:
 * a bit for each letter, 1 << its index. Returns false (after a message)
 * for one it does not know; *first is the first argument after them.
 */
static bool letter_options(size_t argc, char **argv, const char *known, unsigned int *flags,
                           size_t *first)
{
    *flags = 0;
    size_t i = 1;
    for (; i < argc && argv[i][0] == '-' && argv[i][1] != '\0'; i++) {
        for (const char *c = argv[i] + 1; *c != '\0'; c++) {
            const char *at = known;
            while (*at != '\0' && *at != *c) {
                at++;
            }
            if (*at == '\0') {
                console_write(argv[0]);
                console_write(": unknown option -");
                console_putc(*c);
                console_putc('\n');
                return false;
            }
            *flags |= 1u << (at - known);
        }
    }
    *first = i;
    return true;
}

/* The lines of the file argv[first], for sort and uniq: a kmalloc()ed
 * array (and the file's data in *data, to kfree() too); NULL on failure,
 * after a message. */
static struct text_line *read_lines(char **argv, size_t first, size_t extra, void **data,
                                    size_t *count)
{
    char path[PATH_MAX_LENGTH + 1];
    if (!resolve(argv[0], argv[first], path)) {
        return NULL;
    }
    size_t size;
    const enum vfs_error error = vfs_read_all(path, data, &size);
    if (error != VFS_OK) {
        fs_error(argv[0], argv[first], error);
        return NULL;
    }
    *count = text_split_lines(*data, size, NULL, 0);
    struct text_line *lines = kmalloc((*count * (1 + extra) + 1) * sizeof *lines);
    if (lines == NULL) {
        console_write(argv[0]);
        console_write(": out of memory\n");
        kfree(*data);
        return NULL;
    }
    text_split_lines(*data, size, lines, *count);
    return lines;
}

/* A line and its newline (write_text() adds that to text without one). */
static void write_line(struct text_line line)
{
    if (line.length == 0) {
        console_putc('\n');
    } else {
        write_text(line.start, line.length);
    }
}

/* sort [-rnf] file: -r largest first, -n by number, -f case ignored. */
static void command_sort(size_t argc, char **argv)
{
    unsigned int flags;
    size_t first;
    if (!letter_options(argc, argv, "rnf", &flags, &first)) {
        return;
    }
    if (first + 1 != argc) {
        console_write("usage: sort [-rnf] file\n");
        return;
    }
    void *data;
    size_t count;
    struct text_line *lines = read_lines(argv, first, 1, &data, &count);
    if (lines == NULL) {
        return;
    }
    /* "rnf" are bits 0-2, the same as the TEXT_SORT_ flags. */
    text_sort_lines(lines, count, lines + count, flags);
    for (size_t i = 0; i < count; i++) {
        write_line(lines[i]);
    }
    kfree(lines);
    kfree(data);
}

/* uniq [-ci] file: one of each run of equal lines; -c with counts, -i
 * case ignored. */
static void command_uniq(size_t argc, char **argv)
{
    unsigned int flags;
    size_t first;
    if (!letter_options(argc, argv, "ci", &flags, &first)) {
        return;
    }
    if (first + 1 != argc) {
        console_write("usage: uniq [-ci] file\n");
        return;
    }
    void *data;
    size_t count;
    struct text_line *lines = read_lines(argv, first, 0, &data, &count);
    if (lines == NULL) {
        return;
    }
    for (size_t i = 0; i < count;) {
        size_t j = i + 1;
        while (j < count && text_lines_equal(lines[i], lines[j], (flags & 2) != 0)) {
            j++;
        }
        if ((flags & 1) != 0) {
            write_dec_width(j - i, 7);
            console_putc(' ');
        }
        write_line(lines[i]);
        i = j;
    }
    kfree(lines);
    kfree(data);
}

#define DIFF_WORK_MAX (4u * 1024u * 1024u) /* bytes diff's table may take */

/* diff a b: the lines to remove from a ("-") and add ("+") to make b. */
static void command_diff(size_t argc, char **argv)
{
    if (argc != 3) {
        console_write("usage: diff file1 file2\n");
        return;
    }
    void *data_a, *data_b;
    size_t n, m;
    struct text_line *a = read_lines(argv, 1, 0, &data_a, &n);
    if (a == NULL) {
        return;
    }
    struct text_line *b = read_lines(argv, 2, 0, &data_b, &m);
    if (b == NULL) {
        kfree(a);
        kfree(data_a);
        return;
    }
    const size_t work_size = diff_work_size(n, m);
    void *work = work_size <= DIFF_WORK_MAX ? kmalloc(work_size) : NULL;
    struct diff_step *steps = work != NULL ? kmalloc((n + m + 1) * sizeof *steps) : NULL;
    if (steps == NULL) {
        console_write(work_size > DIFF_WORK_MAX ? "diff: the files are too long\n"
                                                : "diff: out of memory\n");
    } else {
        const size_t count = diff_lines(a, n, b, m, work, steps);
        bool changed = false;
        for (size_t i = 0; i < count; i++) {
            if (steps[i].kind == DIFF_SAME) {
                continue;
            }
            changed = true;
            const bool removed = steps[i].kind == DIFF_REMOVED;
            console_putc(removed ? '-' : '+');
            write_line(removed ? a[steps[i].a] : b[steps[i].b]);
        }
        if (!changed) {
            console_write("diff: the files are the same\n");
        }
    }
    kfree(steps);
    kfree(work);
    kfree(a);
    kfree(b);
    kfree(data_a);
    kfree(data_b);
}

static bool number_argument(const char *name, const char *text, uint64_t *value);

/* seq [first] last: the numbers from first (1) to last, one a line. */
static void command_seq(size_t argc, char **argv)
{
    uint64_t first = 1, last;
    if (!need_args(argc, 1, argv[0], "[first] last") ||
        (argc == 3 && !number_argument(argv[0], argv[1], &first)) ||
        !number_argument(argv[0], argv[argc - 1], &last)) {
        return;
    }
    if (last >= first && last - first >= 100000) {
        console_write("seq: at most 100000 numbers\n");
        return;
    }
    for (uint64_t n = first; n <= last; n++) {
        write_dec(n);
        console_putc('\n');
    }
}

/* nl file: the lines, numbered. rev file: each line backwards. */
static void number_or_reverse(size_t argc, char **argv, bool reverse)
{
    if (argc != 2) {
        console_write(reverse ? "usage: rev file\n" : "usage: nl file\n");
        return;
    }
    void *data;
    size_t count;
    struct text_line *lines = read_lines(argv, 1, 0, &data, &count);
    if (lines == NULL) {
        return;
    }
    for (size_t i = 0; i < count; i++) {
        if (!reverse) {
            write_dec_width(i + 1, 6);
            console_write("  ");
            write_line(lines[i]);
            continue;
        }
        char chunk[2] = {0, 0};
        for (size_t k = lines[i].length; k > 0; k--) {
            chunk[0] = lines[i].start[k - 1] == '\0' ? ' ' : lines[i].start[k - 1];
            console_write(chunk);
        }
        console_putc('\n');
    }
    kfree(lines);
    kfree(data);
}

static void command_nl(size_t argc, char **argv)
{
    number_or_reverse(argc, argv, false);
}

static void command_rev(size_t argc, char **argv)
{
    number_or_reverse(argc, argv, true);
}

/* "... | tee file": the text into the file, and on. */
static void command_tee(size_t argc, char **argv)
{
    if (argc != 3) {
        console_write("usage: command | tee file (or: tee file input)\n");
        return;
    }
    char out[PATH_MAX_LENGTH + 1], in[PATH_MAX_LENGTH + 1];
    if (!resolve(argv[0], argv[1], out) || !resolve(argv[0], argv[2], in)) {
        return;
    }
    void *data;
    size_t size;
    enum vfs_error error = vfs_read_all(in, &data, &size);
    if (error != VFS_OK) {
        fs_error(argv[0], argv[2], error);
        return;
    }
    error = vfs_write(out, data, size, false);
    if (error != VFS_OK) {
        fs_error(argv[0], argv[1], error);
    }
    write_text(data, size);
    kfree(data);
}

/* cal [month [year]]: a month's calendar, this month by default, with
 * today marked. */
static void command_cal(size_t argc, char **argv)
{
    struct rtc_date today = {0};
    const char *abbreviation;
    const bool have_today = read_local_time(&today, &abbreviation);
    uint64_t month = have_today ? today.month : 1, year = have_today ? today.year : 2026;
    if ((argc > 1 && !number_argument(argv[0], argv[1], &month)) ||
        (argc > 2 && !number_argument(argv[0], argv[2], &year))) {
        return;
    }
    if (month < 1 || month > 12 || year < 1 || year > 9999) {
        console_write("cal: the month is 1-12 and the year 1-9999\n");
        return;
    }
    const int highlight =
        have_today && today.month == month && today.year == year ? (int)today.day : 0;
    char lines[CALENDAR_LINES][CALENDAR_LINE + 2];
    const int count = calendar_lines((int)year, (int)month, highlight, lines);
    for (int i = 0; i < count; i++) {
        size_t end = strlen(lines[i]);
        while (end > 0 && lines[i][end - 1] == ' ') {
            lines[i][--end] = '\0';
        }
        console_write(lines[i]);
        console_putc('\n');
    }
}

static void command_grep(size_t argc, char **argv)
{
    bool ignore_case = false;
    size_t first = 1;
    if (argc > 1 && strcmp(argv[1], "-i") == 0) {
        ignore_case = true;
        first = 2;
    }
    if (argc < first + 2) {
        console_write("usage: grep [-i] pattern file ...\n");
        return;
    }
    const char *pattern = argv[first];
    const bool several = argc - first - 1 > 1;
    size_t matches = 0;
    for (size_t f = first + 1; f < argc; f++) {
        char path[PATH_MAX_LENGTH + 1];
        void *data;
        size_t size;
        if (!resolve(argv[0], argv[f], path)) {
            continue;
        }
        const enum vfs_error error = vfs_read_all(path, &data, &size);
        if (error != VFS_OK) {
            fs_error(argv[0], argv[f], error);
            continue;
        }
        const char *text = data;
        for (size_t start = 0; start < size;) {
            size_t end = start;
            while (end < size && text[end] != '\n') {
                end++;
            }
            if (text_contains(text + start, end - start, pattern, ignore_case)) {
                if (several) {
                    console_write(argv[f]);
                    console_putc(':');
                }
                write_text(text + start, end - start + (end < size ? 1 : 0));
                matches++;
            }
            start = end + 1;
        }
        kfree(data);
    }
    if (matches == 0) {
        console_write("grep: no matching lines\n");
    }
}

static enum vfs_error hexdump(const char *path)
{
    void *data;
    size_t size;
    const enum vfs_error error = vfs_read_all(path, &data, &size);
    if (error != VFS_OK) {
        return error;
    }
    const uint8_t *bytes = data;
    char line[TEXT_HEXDUMP_LINE];
    for (size_t offset = 0; offset < size; offset += 16) {
        text_hexdump_line(line, offset, bytes + offset, size - offset < 16 ? size - offset : 16);
        console_write(line);
        console_putc('\n');
    }
    kfree(data);
    return VFS_OK;
}

static void command_hexdump(size_t argc, char **argv)
{
    if (need_args(argc, 1, argv[0], "file ...")) {
        for_each_path(argc, argv, hexdump);
    }
}

static char wait_for_char(void);

static void command_edit(size_t argc, char **argv)
{
    char path[PATH_MAX_LENGTH + 1];
    if (need_args(argc, 1, argv[0], "file") && resolve(argv[0], argv[1], path)) {
        edit_file(path, wait_for_char);
    }
}

static void command_mount(size_t argc, char **argv)
{
    (void)argc;
    if (!need_root(argv[0])) {
        return;
    }
    const enum vfs_error error = vfs_mount_disk();
    if (error == VFS_NO_DISK) {
        console_write(argv[0]);
        console_write(": no disk\n");
    }
}

/* umount: take the disk away from /disk. */
static void command_umount(size_t argc, char **argv)
{
    (void)argc;
    if (!need_root(argv[0])) {
        return;
    }
    if (path_within(cwd, VFS_DISK_PATH)) {
        console_write(argv[0]);
        console_write(": leave " VFS_DISK_PATH " first (cd /)\n");
        return;
    }
    if (vfs_unmount_disk() != VFS_OK) {
        console_write(argv[0]);
        console_write(": nothing is mounted at " VFS_DISK_PATH "\n");
        return;
    }
    console_write(VFS_DISK_PATH " unmounted\n");
}

static void report_problem(void *context, const char *problem, const char *name)
{
    (void)context;
    console_write("  ");
    if (name[0] != '\0') {
        console_write(name);
        console_write(": ");
    }
    console_write(problem);
    console_putc('\n');
}

/* checkfs [-f]: check the disk's filesystem; -f frees lost clusters. */
static void command_checkfs(size_t argc, char **argv)
{
    const bool fix = argc > 1 && strcmp(argv[1], "-f") == 0;
    if (argc > 2 || (argc == 2 && !fix)) {
        console_write("usage: checkfs [-f]\n");
        return;
    }
    if (!need_root(argv[0])) {
        return;
    }
    console_write("checking " VFS_DISK_PATH "...\n");
    struct fat_check r;
    const enum vfs_error error = vfs_check_disk(fix, &r, report_problem, NULL);
    if (error != VFS_OK) {
        fs_error(argv[0], VFS_DISK_PATH, error);
        return;
    }
    write_dec(r.files);
    console_write(" files, ");
    write_dec(r.directories);
    console_write(" directories, ");
    write_dec(r.used_clusters);
    console_write(" clusters in use\n");
    const uint32_t problems = r.lost_clusters + r.cross_links + r.bad_chains + r.size_mismatches;
    if (problems == 0 && !r.incomplete) {
        console_write("no problems found\n");
        return;
    }
    const struct {
        const char *name;
        uint32_t count;
    } counts[] = {{" lost clusters", r.lost_clusters},
                  {" cross-linked chains", r.cross_links},
                  {" broken chains", r.bad_chains},
                  {" files of the wrong size", r.size_mismatches}};
    for (size_t i = 0; i < sizeof counts / sizeof counts[0]; i++) {
        if (counts[i].count != 0) {
            write_dec(counts[i].count);
            console_write(counts[i].name);
            console_putc('\n');
        }
    }
    if (r.incomplete) {
        console_write("(too many directories: not all were checked)\n");
    }
    if (r.lost_clusters != 0 && !fix) {
        console_write("checkfs -f frees the lost clusters\n");
    }
}

/* color [name]: the color of text from now on ("default" for the
 * console's own); without a name, the current one and the choices. */
static void command_color(size_t argc, char **argv)
{
    static const struct {
        const char *name;
        int index; /* ANSI 0-15, -1 for none */
    } colors[] = {{"default", -1}, {"gray", 8},     {"red", 9},   {"green", 10}, {"yellow", 11},
                  {"blue", 12},    {"magenta", 13}, {"cyan", 14}, {"white", 15}};
    enum { COUNT = sizeof colors / sizeof colors[0] };
    if (argc == 1) {
        const int now = console_base_color();
        console_write("color: ");
        for (size_t i = 0; i < COUNT; i++) {
            if (colors[i].index == now) {
                console_write(colors[i].name);
            }
        }
        console_write(" (choices:");
        for (size_t i = 0; i < COUNT; i++) {
            console_putc(' ');
            console_write(colors[i].name);
        }
        console_write(")\n");
        return;
    }
    for (size_t i = 0; i < COUNT; i++) {
        if (strcmp(argv[1], colors[i].name) == 0) {
            char sequence[8] = "\x1b[=16m";
            if (colors[i].index >= 0) {
                sequence[3] = (char)('0' + colors[i].index / 10);
                sequence[4] = (char)('0' + colors[i].index % 10);
            }
            console_write(sequence);
            return;
        }
    }
    console_write("color: no color named ");
    console_write(argv[1]);
    console_write(" (type 'color' for the choices)\n");
}

/* install: copy what AUREON OS booted from (the kernel, Limine's UEFI
 * loader and its configuration) onto the FAT disk, so that the disk boots
 * by itself, without the ISO. */
static void command_install(size_t argc, char **argv)
{
    (void)argc;
    if (!need_root(argv[0])) {
        return;
    }
    if (vfs_disk_type()[0] == '\0') {
        console_write(argv[0]);
        console_write(": no FAT disk at " VFS_DISK_PATH " (type 'format disk' to make one)\n");
        return;
    }
    if (boot_files_count() < 2) {
        console_write(argv[0]);
        console_write(": the bootloader did not hand over the boot files\n");
        return;
    }
    console_write("installing AUREON OS on the disk...\n");
    for (size_t i = 0; i < boot_files_count(); i++) {
        const struct boot_file *f = boot_file_at(i);
        char path[PATH_MAX_LENGTH + 1] = VFS_DISK_PATH "/";
        const size_t base = strlen(path);
        size_t n = 0;
        for (; f->path[n] != '\0' && base + n < PATH_MAX_LENGTH; n++) {
            path[base + n] = f->path[n];
        }
        path[base + n] = '\0';
        /* Each directory on the way, then the file. */
        for (size_t k = base; path[k] != '\0'; k++) {
            if (path[k] == '/') {
                path[k] = '\0';
                const enum vfs_error e = vfs_mkdir(path);
                path[k] = '/';
                if (e != VFS_OK && e != VFS_EXISTS) {
                    fs_error(argv[0], path, e);
                    return;
                }
            }
        }
        const enum vfs_error error = vfs_write(path, f->data, f->size, false);
        if (error != VFS_OK) {
            fs_error(argv[0], path, error);
            return;
        }
        console_write("  ");
        console_write(path);
        console_write(" (");
        write_dec(f->size);
        console_write(" bytes)\n");
    }
    console_write("installed: the disk now starts AUREON OS by itself (UEFI)\n");
}

/* mounts: what each part of the tree is. */
static void command_mounts(size_t argc, char **argv)
{
    (void)argc;
    (void)argv;
    console_write("/       memory   files kept in RAM\n");
    console_write("/proc   procfs   the system, live (read-only)\n");
    console_write("/dev    devfs    devices\n");
    char label[12];
    uint64_t total, free;
    if (vfs_disk_usage(label, &total, &free)) {
        console_write(VFS_DISK_PATH "   ");
        console_write(vfs_disk_type());
        console_write("    the disk, \"");
        console_write(label);
        console_write("\"\n");
    } else {
        console_write(VFS_DISK_PATH "   -        nothing mounted\n");
    }
}

static void command_format(size_t argc, char **argv)
{
    if (!need_root(argv[0])) {
        return;
    }
    if (argc < 2 || strcmp(argv[1], "disk") != 0) {
        console_write("format: this erases the whole disk; type 'format disk' to go ahead\n");
        return;
    }
    if (path_within(cwd, VFS_DISK_PATH)) {
        console_write("format: leave " VFS_DISK_PATH " first (cd /)\n");
        return;
    }
    console_write("formatting the disk as FAT32...\n");
    const enum vfs_error error = vfs_format_disk(argc > 2 ? argv[2] : "AUREON");
    if (error != VFS_OK) {
        console_write("format: ");
        console_write(vfs_error_name(error));
        console_putc('\n');
        return;
    }
    users_keep(); /* the accounts were on it */
}

static void command_df(size_t argc, char **argv)
{
    (void)argc;
    (void)argv;
    console_write("/      in memory: ");
    write_dec(vfs_memory_bytes());
    console_write(" bytes in files\n");
    char label[12];
    uint64_t total, free;
    if (vfs_disk_usage(label, &total, &free)) {
        console_write(VFS_DISK_PATH "  ");
        console_write(vfs_disk_type());
        console_write(" \"");
        console_write(label);
        console_write("\": ");
        write_dec(free / 1024);
        console_write(" KiB free of ");
        write_dec(total / 1024);
        console_write(" KiB\n");
    } else {
        console_write(VFS_DISK_PATH "  not mounted\n");
    }
}

/* A decimal number of at most 18 digits. */
static bool parse_number(const char *text, uint64_t *value)
{
    uint64_t result = 0;
    size_t digits = 0;
    for (; text[digits] != '\0'; digits++) {
        if (text[digits] < '0' || text[digits] > '9' || digits >= 18) {
            return false;
        }
        result = result * 10 + (uint64_t)(text[digits] - '0');
    }
    *value = result;
    return digits > 0;
}

static bool number_argument(const char *name, const char *text, uint64_t *value)
{
    if (parse_number(text, value)) {
        return true;
    }
    console_write(name);
    console_write(": not a number: ");
    console_write(text);
    console_putc('\n');
    return false;
}

static void command_sleep(size_t argc, char **argv)
{
    uint64_t seconds;
    if (!need_args(argc, 1, argv[0], "seconds") || !number_argument(argv[0], argv[1], &seconds)) {
        return;
    }
    sched_sleep(seconds * 1000000000u / pit_tick_length_ns());
}

/* Count the primes below a number, the slow way: work for the CPU. */
static void command_primes(size_t argc, char **argv)
{
    uint64_t limit;
    if (!need_args(argc, 1, argv[0], "limit") || !number_argument(argv[0], argv[1], &limit)) {
        return;
    }
    uint64_t count = 0;
    for (uint64_t n = 2; n < limit; n++) {
        if (sched_exit_requested()) {
            return; /* killed in the background */
        }
        bool prime = true;
        for (uint64_t d = 2; d * d <= n; d++) {
            if (n % d == 0) {
                prime = false;
                break;
            }
        }
        count += prime;
    }
    char number[FORMAT_DEC_U64_BUFFER_SIZE];
    format_dec_u64(number, sizeof number, count);
    console_write(number);
    console_write(" primes below ");
    console_write(argv[1]);
    console_putc('\n');
}

/* calc: the words make one expression (see lib/expr.h); prints the value
 * in decimal and hex. */
static void command_calc(size_t argc, char **argv)
{
    if (!need_args(argc, 1, argv[0], "expression")) {
        return;
    }
    char text[LINE_EDITOR_MAX + 1];
    size_t n = 0;
    for (size_t i = 1; i < argc; i++) {
        for (const char *c = argv[i]; *c != '\0' && n < LINE_EDITOR_MAX; c++) {
            text[n++] = *c;
        }
        if (i + 1 < argc && n < LINE_EDITOR_MAX) {
            text[n++] = ' ';
        }
    }
    text[n] = '\0';
    const struct expr_result r = expr_evaluate(text);
    if (r.error != EXPR_OK) {
        console_write("calc: ");
        console_write(expr_error_name(r.error));
        console_write("\n  ");
        console_write(text);
        console_write("\n  ");
        for (size_t i = 0; i < r.position; i++) {
            console_putc(' ');
        }
        console_write("^\n");
        return;
    }
    if (r.value < 0) {
        console_putc('-');
        write_dec(0 - (uint64_t)r.value);
    } else {
        write_dec((uint64_t)r.value);
    }
    char hex[FORMAT_HEX_U64_BUFFER_SIZE];
    format_hex_u64(hex, sizeof hex, (uint64_t)r.value, 1);
    console_write("  ");
    console_write(hex);
    console_putc('\n');
}

static void execute(char *typed);
static void command_desktop(size_t argc, char **argv);
static void command_find(size_t argc, char **argv);

#define EXPANDED_LINE_MAX 511 /* a line with its variables' values */

/* Shell variables: set NAME value, then $NAME in any line. */
#define VARIABLES      32
#define VARIABLE_NAME  31
#define VARIABLE_VALUE 127

static struct {
    char name[VARIABLE_NAME + 1];
    char value[VARIABLE_VALUE + 1];
} variables[VARIABLES];

/* The variables as "NAME=value" strings for a program's environment, in
 * kmalloc()ed copies (see free_environment()); how many. */
static size_t environment(char **envp, size_t max)
{
    size_t n = 0;
    for (size_t i = 0; i < VARIABLES && n < max; i++) {
        if (variables[i].name[0] == '\0') {
            continue;
        }
        const size_t name_length = strlen(variables[i].name);
        const size_t value_length = strlen(variables[i].value);
        char *text = kmalloc(name_length + 1 + value_length + 1);
        if (text == NULL) {
            break; /* a shorter environment, not a failed program */
        }
        memcpy(text, variables[i].name, name_length);
        text[name_length] = '=';
        memcpy(text + name_length + 1, variables[i].value, value_length + 1);
        envp[n++] = text;
    }
    return n;
}

static void free_environment(char **envp, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        kfree(envp[i]);
    }
}

static int find_variable(const char *name, size_t length)
{
    for (int i = 0; i < VARIABLES; i++) {
        if (variables[i].name[0] != '\0' && strlen(variables[i].name) == length &&
            memcmp(variables[i].name, name, length) == 0) {
            return i;
        }
    }
    return -1;
}

/* The last program's exit status, for $?. */
static char last_status[FORMAT_DEC_U64_BUFFER_SIZE + 1] = "0";

static void set_last_status(int status)
{
    if (status < 0) {
        last_status[0] = '-';
        format_dec_u64(last_status + 1, sizeof last_status - 1, (uint64_t)(-(int64_t)status));
    } else {
        format_dec_u64(last_status, sizeof last_status, (uint64_t)status);
    }
}

static const char *lookup_variable(void *context, const char *name, size_t length)
{
    (void)context;
    if (length == 1 && name[0] == '?') {
        return last_status;
    }
    if (length == 3 && memcmp(name, "PWD", 3) == 0) {
        return cwd;
    }
    const int i = find_variable(name, length);
    return i >= 0 ? variables[i].value : NULL;
}

/* set: list the variables. set NAME value ...: give it the words. */
static void command_set(size_t argc, char **argv)
{
    if (argc == 1) {
        console_write("PWD=");
        console_write(cwd);
        console_putc('\n');
        for (int i = 0; i < VARIABLES; i++) {
            if (variables[i].name[0] != '\0') {
                console_write(variables[i].name);
                console_putc('=');
                console_write(variables[i].value);
                console_putc('\n');
            }
        }
        return;
    }
    const size_t length = strlen(argv[1]);
    if (!expand_valid_name(argv[1], length) || length > VARIABLE_NAME ||
        strcmp(argv[1], "PWD") == 0) {
        console_write("set: not a name you can set: ");
        console_write(argv[1]);
        console_putc('\n');
        return;
    }
    char value[VARIABLE_VALUE + 1];
    size_t n = 0;
    for (size_t i = 2; i < argc; i++) {
        for (const char *c = argv[i]; *c != '\0'; c++) {
            if (n == VARIABLE_VALUE) {
                console_write("set: the value is too long\n");
                return;
            }
            value[n++] = *c;
        }
        if (i + 1 < argc && n < VARIABLE_VALUE) {
            value[n++] = ' ';
        }
    }
    value[n] = '\0';
    int slot = find_variable(argv[1], length);
    for (int i = 0; i < VARIABLES && slot < 0; i++) {
        if (variables[i].name[0] == '\0') {
            slot = i;
        }
    }
    if (slot < 0) {
        console_write("set: too many variables\n");
        return;
    }
    memcpy(variables[slot].name, argv[1], length + 1);
    memcpy(variables[slot].value, value, n + 1);
}

static void run_line(size_t argc, char **argv, bool background);

/* time command ...: run it, then say how long it took. */
static void command_time(size_t argc, char **argv)
{
    if (!need_args(argc, 1, argv[0], "command ...")) {
        return;
    }
    const uint64_t tick_ns = pit_tick_length_ns();
    const uint64_t start = pit_ticks();
    run_line(argc - 1, argv + 1, false);
    const uint64_t ms = (pit_ticks() - start) * tick_ns / 1000000u;
    console_write("time: ");
    write_dec(ms / 1000);
    console_putc('.');
    const uint64_t thousandths = ms % 1000;
    console_putc((char)('0' + thousandths / 100));
    console_putc((char)('0' + thousandths / 10 % 10));
    console_putc((char)('0' + thousandths % 10));
    console_write(" s\n");
}

/* alias: list them. alias name command ...: the name, typed first on a
 * line, stands for the words. unalias name: forget it. */
#define ALIASES    16
#define ALIAS_NAME 15
#define ALIAS_TEXT 119

static struct {
    char name[ALIAS_NAME + 1];
    char text[ALIAS_TEXT + 1];
} aliases[ALIASES];

static const struct command *find_command(const char *name);

/* Whether a word has a space in it (it was quoted). */
static bool strchr_space(const char *word)
{
    for (; *word != '\0'; word++) {
        if (*word == ' ') {
            return true;
        }
    }
    return false;
}

static int find_alias(const char *name, size_t length)
{
    for (int i = 0; i < ALIASES; i++) {
        if (aliases[i].name[0] != '\0' && strlen(aliases[i].name) == length &&
            memcmp(aliases[i].name, name, length) == 0) {
            return i;
        }
    }
    return -1;
}

static size_t command_total(void);
static void command_waitpid(size_t argc, char **argv);

/* which name ...: what each name runs: an alias, a shell command, or a
 * program in /bin. */
static void command_which(size_t argc, char **argv)
{
    if (!need_args(argc, 1, argv[0], "name ...")) {
        return;
    }
    for (size_t i = 1; i < argc; i++) {
        console_write(argv[i]);
        const size_t length = strlen(argv[i]);
        const int alias = find_alias(argv[i], length);
        char path[PATH_MAX_LENGTH + 1] = "/bin/";
        const bool fits = length + 5 < sizeof path;
        if (fits) {
            memcpy(path + 5, argv[i], length + 1);
        }
        struct vfs_stat st;
        if (alias >= 0) {
            console_write(": an alias for ");
            console_write(aliases[alias].text);
        } else if (find_command(argv[i]) != NULL) {
            console_write(": a shell command");
        } else if (fits && vfs_stat(path, &st) == VFS_OK && !st.directory) {
            console_write(": ");
            console_write(path);
        } else {
            console_write(": not found");
        }
        console_putc('\n');
    }
}

/* neofetch: the system at a glance, beside a logo. */
static void command_neofetch(size_t argc, char **argv)
{
    (void)argc;
    (void)argv;
    static const char *const logo[] = {
        "\x1b[96m        /\\        ",  "\x1b[96m       /  \\       ",
        "\x1b[94m      / /\\ \\      ", "\x1b[94m     / /  \\ \\     ",
        "\x1b[95m    / /____\\ \\    ", "\x1b[95m   / ________ \\   ",
        "\x1b[35m  /_/        \\_\\  ", "                    ",
    };
    enum { LOGO_ROWS = sizeof logo / sizeof logo[0] };
    char brand[CPUID_BRAND_SIZE];
    const bool have_brand = read_brand(brand);
    const struct framebuffer_info *fb = framebuffer_get();
    const uint64_t seconds = pit_ticks() * pit_tick_length_ns() / 1000000000u;
    for (size_t row = 0; row < LOGO_ROWS + 2; row++) {
        console_write(row < LOGO_ROWS ? logo[row] : "                    ");
        console_write(COLOR_RESET " ");
        switch (row) {
        case 0:
            console_write("\x1b[96mroot\x1b[0m@\x1b[96maureon" COLOR_RESET);
            break;
        case 1:
            console_write(COLOR_DIM "-----------" COLOR_RESET);
            break;
        case 2:
            console_write(COLOR_NAME "OS" COLOR_RESET "       " AUREON_NAME
                                     " " AUREON_VERSION_STRING " x86_64");
            break;
        case 3:
            console_write(COLOR_NAME "Uptime" COLOR_RESET "   ");
            if (seconds >= 3600) {
                write_dec(seconds / 3600);
                console_write(" h ");
            }
            write_dec(seconds / 60 % 60);
            console_write(" min ");
            write_dec(seconds % 60);
            console_write(" s");
            break;
        case 4:
            console_write(COLOR_NAME "Shell" COLOR_RESET "    aureon, ");
            write_dec(command_total());
            console_write(" commands, ");
            write_dec(program_count);
            console_write(" programs");
            break;
        case 5:
            console_write(COLOR_NAME "CPU" COLOR_RESET "      ");
            console_write(have_brand ? brand : "unknown");
            break;
        case 6:
            console_write(COLOR_NAME "Memory" COLOR_RESET "   ");
            write_dec((pmm_tracked_page_count() - pmm_free_page_count()) * 4 / 1024);
            console_write(" MiB / ");
            write_dec(pmm_tracked_page_count() * 4 / 1024);
            console_write(" MiB");
            break;
        case 7:
            console_write(COLOR_NAME "Display" COLOR_RESET "  ");
            if (fb != NULL) {
                write_dec(fb->width);
                console_putc('x');
                write_dec(fb->height);
            } else {
                console_write("serial only");
            }
            break;
        case 9:
            for (int color = 0; color < 8; color++) {
                console_write("\x1b[");
                write_dec((uint64_t)(90 + color));
                console_write("m###");
            }
            console_write(COLOR_RESET);
            break;
        default:
            break;
        }
        console_putc('\n');
    }
}

static void command_alias(size_t argc, char **argv)
{
    if (argc == 1) {
        for (int i = 0; i < ALIASES; i++) {
            if (aliases[i].name[0] != '\0') {
                console_write(aliases[i].name);
                console_write(" = ");
                console_write(aliases[i].text);
                console_putc('\n');
            }
        }
        return;
    }
    const size_t length = strlen(argv[1]);
    if (argc == 2 || length > ALIAS_NAME || find_command(argv[1]) != NULL) {
        console_write(argc == 2 ? "usage: alias [name command ...]\n"
                                : "alias: not a name you can use: ");
        if (argc > 2) {
            console_write(argv[1]);
            console_putc('\n');
        }
        return;
    }
    char text[ALIAS_TEXT + 1];
    size_t n = 0;
    for (size_t i = 2; i < argc; i++) {
        const size_t word = strlen(argv[i]);
        const bool spaced = strchr_space(argv[i]);
        if (n + word + (spaced ? 2 : 0) + 1 > ALIAS_TEXT) {
            console_write("alias: the command is too long\n");
            return;
        }
        if (spaced) {
            text[n++] = '"';
        }
        memcpy(text + n, argv[i], word);
        n += word;
        if (spaced) {
            text[n++] = '"';
        }
        text[n++] = ' ';
    }
    text[n - 1] = '\0';
    int slot = find_alias(argv[1], length);
    for (int i = 0; i < ALIASES && slot < 0; i++) {
        if (aliases[i].name[0] == '\0') {
            slot = i;
        }
    }
    if (slot < 0) {
        console_write("alias: too many aliases\n");
        return;
    }
    memcpy(aliases[slot].name, argv[1], length + 1);
    memcpy(aliases[slot].text, text, n);
}

static void command_unalias(size_t argc, char **argv)
{
    if (!need_args(argc, 1, argv[0], "name ...")) {
        return;
    }
    for (size_t i = 1; i < argc; i++) {
        const int slot = find_alias(argv[i], strlen(argv[i]));
        if (slot >= 0) {
            aliases[slot].name[0] = '\0';
        }
    }
}

/* `typed` with an alias in its first word replaced (once: not again in
 * the replacement), into out[0 .. size). False if it does not fit. */
static bool apply_alias(const char *typed, char *out, size_t size)
{
    size_t start = 0;
    while (typed[start] == ' ') {
        start++;
    }
    size_t end = start;
    while (typed[end] != '\0' && typed[end] != ' ') {
        end++;
    }
    const int slot = find_alias(typed + start, end - start);
    const char *head = slot >= 0 ? aliases[slot].text : "";
    const size_t head_length = strlen(head);
    const char *rest = slot >= 0 ? typed + end : typed;
    const size_t rest_length = strlen(rest);
    if (head_length + rest_length + 1 > size) {
        return false;
    }
    memcpy(out, head, head_length);
    memcpy(out + head_length, rest, rest_length + 1);
    return true;
}

static void command_unset(size_t argc, char **argv)
{
    if (!need_args(argc, 1, argv[0], "name ...")) {
        return;
    }
    for (size_t i = 1; i < argc; i++) {
        const int slot = find_variable(argv[i], strlen(argv[i]));
        if (slot >= 0) {
            variables[slot].name[0] = '\0';
        }
    }
}

/* Whether Ctrl+C was pressed while the line runs, on the keyboard or the
 * serial port (whose other input is dropped meanwhile). */
static bool interrupted(void)
{
    if (sched_current_id() != 0) {
        return sched_exit_requested(); /* a background job: only kill stops it */
    }
    bool interrupt = keyboard_take_interrupt();
    char byte;
    while (uart16550_read(&byte)) {
        interrupt |= byte == KEYBOARD_CTRL_C;
    }
    return interrupt;
}

/* Set when Ctrl+C stopped a program: a script stops too. */
static bool program_stopped;

#define SCRIPT_LINE_MAX 255
#define SCRIPT_DEPTH    4 /* scripts that run scripts */

/* run file [args]: each line of the file as a command. Empty lines and
 * lines starting with # are skipped; $1 to $9 are the arguments, $0 the
 * file. Ctrl+C stops it between lines. */
static void command_run(size_t argc, char **argv)
{
    static unsigned int depth;
    char path[PATH_MAX_LENGTH + 1];
    if (!need_args(argc, 1, argv[0], "file [args ...]") || !resolve(argv[0], argv[1], path)) {
        return;
    }
    if (depth == SCRIPT_DEPTH) {
        console_write("run: scripts nested too deeply\n");
        return;
    }
    void *data;
    size_t size;
    const enum vfs_error error = vfs_read_all(path, &data, &size);
    if (error != VFS_OK) {
        fs_error(argv[0], argv[1], error);
        return;
    }
    depth++;
    const char *text = data;
    unsigned int number = 0;
    for (size_t start = 0; start < size;) {
        size_t end = start;
        while (end < size && text[end] != '\n') {
            end++;
        }
        number++;
        char line[SCRIPT_LINE_MAX + 1];
        size_t n = 0;
        bool too_long = false;
        for (size_t i = start; i < end; i++) {
            const char *insert = NULL;
            if (text[i] == '$' && i + 1 < end && text[i + 1] >= '0' && text[i + 1] <= '9') {
                const size_t k = (size_t)(text[i + 1] - '0') + 1;
                insert = k < argc ? argv[k] : "";
                i++;
            }
            if (insert == NULL) {
                too_long |= n == SCRIPT_LINE_MAX;
                if (!too_long && text[i] != '\r') {
                    line[n++] = text[i];
                }
                continue;
            }
            for (; *insert != '\0'; insert++) {
                too_long |= n == SCRIPT_LINE_MAX;
                if (!too_long) {
                    line[n++] = *insert;
                }
            }
        }
        line[n] = '\0';
        start = end + 1;
        size_t first = 0;
        while (line[first] == ' ' || line[first] == '\t') {
            first++;
        }
        if (line[first] == '\0' || line[first] == '#') {
            continue;
        }
        if (too_long) {
            console_write("run: line ");
            write_dec(number);
            console_write(" is too long\n");
            break;
        }
        program_stopped = false;
        execute(line + first);
        if (interrupted() || program_stopped) {
            console_write("run: stopped\n");
            break;
        }
    }
    depth--;
    kfree(data);
}

static const char *state_name(const struct sched_info *info)
{
    if (info->current) {
        return "running";
    }
    return info->state == SCHED_SLEEPING  ? "sleeping"
           : info->state == SCHED_BLOCKED ? "blocked"
                                          : "ready";
}

/* Write `text` right-aligned in `width` columns. */
static void write_right(const char *text, size_t width)
{
    for (size_t i = strlen(text); i < width; i++) {
        console_putc(' ');
    }
    console_write(text);
}

static void command_ps(size_t argc, char **argv)
{
    (void)argc;
    (void)argv;
    struct sched_info threads[SCHED_MAX_THREADS];
    const size_t count = sched_list(threads, SCHED_MAX_THREADS);
    console_write("  ID  STATE       TICKS  NAME\n");
    for (size_t i = 0; i < count; i++) {
        char number[FORMAT_DEC_U64_BUFFER_SIZE];
        format_dec_u64(number, sizeof number, threads[i].id);
        write_right(number, 4);
        console_write("  ");
        const char *state = state_name(&threads[i]);
        console_write(state);
        format_dec_u64(number, sizeof number, threads[i].ticks);
        write_right(number, 17 - strlen(state));
        console_write("  ");
        console_write(threads[i].name);
        console_putc('\n');
    }
}

/* top: the threads, with the share of the CPU each used in the last
 * second, and memory; drawn again every second until q (or Ctrl+C). */
static void command_top(size_t argc, char **argv)
{
    (void)argc;
    (void)argv;
    uint32_t last_id[SCHED_MAX_THREADS] = {0};
    uint64_t last_ticks[SCHED_MAX_THREADS] = {0};
    size_t last_count = 0;
    uint64_t last_time = pit_ticks();
    for (bool quit = false; !quit;) {
        struct sched_info threads[SCHED_MAX_THREADS];
        const size_t count = sched_list(threads, SCHED_MAX_THREADS);
        const uint64_t now = pit_ticks();
        const uint64_t elapsed = now - last_time > 0 ? now - last_time : 1;
        const struct kheap_stats heap = kheap_stats();
        console_clear();
        console_write("top - " AUREON_NAME ", up ");
        write_dec(now * pit_tick_length_ns() / 1000000000u);
        console_write(" s, ");
        write_dec(count);
        console_write(" threads; q quits\nmemory: ");
        write_dec(pmm_free_page_count() * 4 / 1024);
        console_write(" MiB free of ");
        write_dec(pmm_tracked_page_count() * 4 / 1024);
        console_write(" MiB, heap ");
        write_dec(heap.used_bytes / 1024);
        console_write(" KiB used\n\n  ID  STATE      CPU%       TICKS  NAME\n");
        for (size_t i = 0; i < count; i++) {
            uint64_t before = threads[i].ticks; /* new: counted from now */
            for (size_t k = 0; k < last_count; k++) {
                if (last_id[k] == threads[i].id) {
                    before = last_ticks[k];
                }
            }
            const uint64_t used = threads[i].ticks - before;
            const uint64_t percent = used * 100 / elapsed > 100 ? 100 : used * 100 / elapsed;
            char number[FORMAT_DEC_U64_BUFFER_SIZE];
            format_dec_u64(number, sizeof number, threads[i].id);
            write_right(number, 4);
            console_write("  ");
            const char *state = state_name(&threads[i]);
            console_write(state);
            format_dec_u64(number, sizeof number, percent);
            write_right(number, 12 - strlen(state));
            format_dec_u64(number, sizeof number, threads[i].ticks);
            write_right(number, 12);
            console_write("  ");
            console_write(threads[i].name);
            console_putc('\n');
            last_id[i] = threads[i].id;
            last_ticks[i] = threads[i].ticks;
        }
        last_count = count;
        last_time = now;
        /* A second, watching for q on the keyboard or the serial port. */
        const uint64_t until = now + 1000000000u / pit_tick_length_ns();
        for (uint64_t at = pit_ticks(); !quit && at < until; at = pit_ticks()) {
            char c;
            wait_prepare(&input_wait); /* a key wakes it: kernel/waitq.h */
            const bool typed = keyboard_read_char(&c);
            quit = (typed && (c == 'q' || c == 0x1b)) || keyboard_take_interrupt();
            while (!quit && uart16550_read(&c)) {
                quit = c == 'q' || c == KEYBOARD_CTRL_C;
            }
            if (!quit) {
                wait_sleep(until - at);
            }
        }
        wait_finish(&input_wait);
    }
    console_clear();
    console_write("top: quit\n");
}

static void command_kill(size_t argc, char **argv)
{
    uint64_t id;
    if (!need_args(argc, 1, argv[0], "id") || !number_argument(argv[0], argv[1], &id)) {
        return;
    }
    if (id > UINT32_MAX || !sched_kill((uint32_t)id)) {
        console_write("kill: no thread ");
        console_write(argv[1]);
        console_write(" to end (not the shell)\n");
        return;
    }
    /* A program, or a thread holding a lock, ends a moment later: at its
     * next return to user mode, or when it lets go. Wait for that. */
    if (!sched_wait_end((uint32_t)id, 300)) {
        console_write("kill: thread ");
        console_write(argv[1]);
        console_write(" was asked to end, and has not yet\n");
    }
}

static void write_ip(net_ip ip)
{
    char text[NET_IP_TEXT_SIZE];
    net_format_ip(ip, text);
    console_write(text);
}

static void write_cat(const char *path);

/* netstat: what the network stack has counted, its TCP connections and
 * its ARP cache. */
static void command_netstat(size_t argc, char **argv)
{
    (void)argc;
    (void)argv;
    uint8_t mac[6];
    struct net_config config;
    if (!net_info(mac, &config)) {
        console_write("netstat: no network card\n");
        return;
    }
    console_write("card             ");
    console_write(nic_driver());
    console_putc('\n');
    struct net_stats stats;
    net_get_stats(&stats);
    const struct {
        const char *name;
        uint64_t value;
    } counters[] = {
        {"frames received  ", stats.frames_in}, {"frames sent      ", stats.frames_out},
        {"  ARP            ", stats.arp_in},    {"  ICMP           ", stats.icmp_in},
        {"  UDP            ", stats.udp_in},    {"  TCP            ", stats.tcp_in},
        {"  ignored        ", stats.ignored},   {"interrupts       ", net_interrupt_count()},
    };
    for (size_t i = 0; i < sizeof counters / sizeof counters[0]; i++) {
        console_write(counters[i].name);
        write_dec(counters[i].value);
        console_putc('\n');
    }
    console_write("\nTCP connections:\n");
    write_cat("/proc/tcp");
    console_write("\nARP cache:\n");
    write_cat("/proc/arp");
}

/* A file's text on the console, as cat shows it. */
static void write_cat(const char *path)
{
    void *data;
    size_t size;
    if (vfs_read_all(path, &data, &size) == VFS_OK) {
        write_text(data, size);
        kfree(data);
    }
}

static void command_ifconfig(size_t argc, char **argv)
{
    (void)argc;
    (void)argv;
    uint8_t mac[6];
    struct net_config config;
    if (!net_info(mac, &config)) {
        console_write("no network card\n");
        return;
    }
    char mac_text[NET_MAC_TEXT_SIZE];
    net_format_mac(mac, mac_text);
    console_write("eth0  MAC ");
    console_write(mac_text);
    console_write(nic_link_up() ? ", link up\n" : ", link down\n");
    unsigned int prefix = 0;
    for (net_ip m = config.netmask; (m & 0x80000000u) != 0; m <<= 1) {
        prefix++;
    }
    console_write("      address ");
    write_ip(config.address);
    console_putc('/');
    write_dec(prefix);
    console_write(", gateway ");
    write_ip(config.gateway);
    console_write(", DNS ");
    write_ip(config.dns);
    uint32_t left, renewals;
    if (net_lease(&left, &renewals)) {
        console_write("\n      DHCP lease: ");
        write_dec(left);
        console_write(" s left, renewed ");
        write_dec(renewals);
        console_write(renewals == 1 ? " time" : " times");
    }
    uint64_t sent, received, errors;
    nic_counters(&sent, &received, &errors);
    console_write("\n      frames: ");
    write_dec(sent);
    console_write(" sent, ");
    write_dec(received);
    console_write(" received, ");
    write_dec(errors);
    console_write(" with errors\n");
}

/* `name`'s address, reporting failure as "command: name: reason". */
static bool lookup(const char *command, const char *name, net_ip server, uint16_t port, net_ip *ip)
{
    const enum net_lookup result = net_lookup(name, server, port, ip);
    if (result == NET_LOOKUP_FOUND) {
        return true;
    }
    console_write(command);
    console_write(": ");
    console_write(name);
    console_write(": ");
    console_write(net_lookup_error(result));
    console_putc('\n');
    return false;
}

/* A port number argument: 1-65535. */
static bool port_argument(const char *command, const char *text, uint16_t *port)
{
    uint64_t value;
    if (!number_argument(command, text, &value)) {
        return false;
    }
    if (value == 0 || value > 65535) {
        console_write(command);
        console_write(": not a port number: ");
        console_write(text);
        console_putc('\n');
        return false;
    }
    *port = (uint16_t)value;
    return true;
}

/* Received bytes, as text: carriage returns left out, other unprintable
 * bytes as '.'. */
static void write_received(const uint8_t *data, size_t size)
{
    for (size_t i = 0; i < size; i++) {
        const char c = (char)data[i];
        if (c != '\r') {
            console_putc(c == '\n' || c == '\t' || (c >= ' ' && c <= '~') ? c : '.');
        }
    }
}

/* udp-send host port text ...: send the words as one datagram, and show
 * a reply if one comes within two seconds. */
static void command_udp_send(size_t argc, char **argv)
{
    net_ip ip;
    uint16_t port;
    if (!need_args(argc, 3, argv[0], "host port text ...") ||
        !port_argument(argv[0], argv[2], &port) || !lookup(argv[0], argv[1], 0, DNS_PORT, &ip)) {
        return;
    }
    char text[512];
    size_t n = 0;
    for (size_t i = 3; i < argc; i++) {
        for (const char *c = argv[i]; *c != '\0' && n + 1 < sizeof text; c++) {
            text[n++] = *c;
        }
        if (i + 1 < argc && n + 1 < sizeof text) {
            text[n++] = ' ';
        }
    }
    const uint16_t local = (uint16_t)(49152 + pit_ticks() % 10000);
    if (!net_udp_send(ip, local, port, text, n)) {
        console_write("udp-send: no answer to ARP from the host or the gateway\n");
        return;
    }
    console_write("sent ");
    write_dec(n);
    console_write(n == 1 ? " byte\n" : " bytes\n");
    uint8_t reply[512];
    net_ip from;
    uint16_t from_port;
    const long got = net_udp_receive(local, reply, sizeof reply, 2000, &from, &from_port);
    if (got >= 0) {
        console_write("reply from ");
        write_ip(from);
        console_putc(':');
        write_dec(from_port);
        console_write(": ");
        write_received(reply, (size_t)got);
        console_putc('\n');
    }
}

/* udp-listen port [seconds]: show the datagrams that come to the port,
 * for 10 seconds or as many as given (or until Ctrl+C). */
static void command_udp_listen(size_t argc, char **argv)
{
    uint16_t port;
    uint64_t seconds = 10;
    if (!need_args(argc, 1, argv[0], "port [seconds]") || !port_argument(argv[0], argv[1], &port) ||
        (argc > 2 && !number_argument(argv[0], argv[2], &seconds))) {
        return;
    }
    console_write("listening on UDP port ");
    write_dec(port);
    console_write("...\n");
    const uint64_t until = pit_ticks() + seconds * 1000000000u / pit_tick_length_ns();
    size_t count = 0;
    while (pit_ticks() < until && !interrupted()) {
        uint8_t data[512];
        net_ip from;
        uint16_t from_port;
        const long got = net_udp_receive(port, data, sizeof data, 200, &from, &from_port);
        if (got < 0) {
            continue;
        }
        count++;
        write_ip(from);
        console_putc(':');
        write_dec(from_port);
        console_write(": ");
        write_received(data, (size_t)got);
        console_putc('\n');
    }
    write_dec(count);
    console_write(count == 1 ? " datagram\n" : " datagrams\n");
}

/* nc host port [line ...]: connect over TCP, send each line (ending it
 * with CR LF), and show what comes back until the other side closes, it
 * goes quiet for 3 seconds, or Ctrl+C. */
static void command_nc(size_t argc, char **argv)
{
    net_ip ip;
    uint16_t port;
    if (!need_args(argc, 2, argv[0], "host port [line ...]") ||
        !port_argument(argv[0], argv[2], &port) || !lookup(argv[0], argv[1], 0, DNS_PORT, &ip)) {
        return;
    }
    const int connection = tcp_connect(ip, port, 5000);
    if (connection < 0) {
        console_write("nc: ");
        console_write(tcp_error_name(connection));
        console_putc('\n');
        return;
    }
    for (size_t i = 3; i < argc; i++) {
        int r = tcp_send(connection, argv[i], strlen(argv[i]), 5000);
        if (r == TCP_OK) {
            r = tcp_send(connection, "\r\n", 2, 5000);
        }
        if (r != TCP_OK) {
            console_write("nc: ");
            console_write(tcp_error_name(r));
            console_putc('\n');
            tcp_close(connection);
            return;
        }
    }
    size_t total = 0;
    uint64_t quiet = 0;
    while (quiet < 3000 && !interrupted()) {
        uint8_t data[512];
        const long got = tcp_receive(connection, data, sizeof data, 100);
        if (got == TCP_TIMEOUT) {
            quiet += 100;
            continue;
        }
        if (got <= 0) {
            break; /* closed, or reset */
        }
        quiet = 0;
        total += (size_t)got;
        write_received(data, (size_t)got);
    }
    tcp_close(connection);
    console_write("\nnc: ");
    write_dec(total);
    console_write(" bytes received\n");
}

/* The file name a download is saved under by default: the URL path's last
 * part, without a query. */
static void default_file_name(const char *path, char *out, size_t size)
{
    const char *start = path;
    const char *end = path;
    for (const char *c = path; *c != '\0' && *c != '?'; c++) {
        if (*c == '/') {
            start = c + 1;
        }
        end = c + 1;
    }
    size_t n = 0;
    for (const char *c = start; c < end && n + 1 < size; c++) {
        out[n++] = *c;
    }
    if (n == 0) {
        const char *index = "index.html";
        for (; index[n] != '\0' && n + 1 < size; n++) {
            out[n] = index[n];
        }
    }
    out[n] = '\0';
}

/* The web server: httpd [directory] [port]. */
#define HTTPD_REQUEST_MAX 2048
#define HTTPD_TIMEOUT_MS  5000

struct page {
    char *data;
    size_t size, capacity;
};

static void page_add(struct page *page, const char *text)
{
    for (; *text != '\0'; text++) {
        if (page->size == page->capacity) {
            const size_t capacity = page->capacity == 0 ? 1024 : page->capacity * 2;
            char *bigger = kmalloc(capacity);
            if (bigger == NULL) {
                return; /* the page comes out cut short */
            }
            memcpy(bigger, page->data, page->size);
            kfree(page->data);
            page->data = bigger;
            page->capacity = capacity;
        }
        page->data[page->size++] = *text;
    }
}

/* Text for HTML: <, > and & escaped. */
static void page_add_escaped(struct page *page, const char *text)
{
    char one[2] = {0, 0};
    for (; *text != '\0'; text++) {
        if (*text == '<') {
            page_add(page, "&lt;");
        } else if (*text == '>') {
            page_add(page, "&gt;");
        } else if (*text == '&') {
            page_add(page, "&amp;");
        } else {
            one[0] = *text;
            page_add(page, one);
        }
    }
}

struct listing_page {
    struct page *page;
    const char *base; /* the URL path of the directory, ending in '/' */
};

static void add_listing_entry(void *context, const char *name, bool directory, uint64_t size)
{
    const struct listing_page *l = context;
    page_add(l->page, "<li><a href=\"");
    page_add_escaped(l->page, l->base);
    page_add_escaped(l->page, name);
    page_add(l->page, directory ? "/\">" : "\">");
    page_add_escaped(l->page, name);
    page_add(l->page, directory ? "/</a></li>\n" : "</a> ");
    if (!directory) {
        char number[FORMAT_DEC_U64_BUFFER_SIZE];
        format_dec_u64(number, sizeof number, size);
        page_add(l->page, number);
        page_add(l->page, " bytes</li>\n");
    }
}

static void httpd_respond(int connection, unsigned int status, const char *type, const void *body,
                          size_t size, bool head_only)
{
    char number[FORMAT_DEC_U64_BUFFER_SIZE];
    struct page h = {0};
    format_dec_u64(number, sizeof number, status);
    page_add(&h, "HTTP/1.0 ");
    page_add(&h, number);
    page_add(&h, " ");
    page_add(&h, http_reason(status));
    page_add(&h, "\r\nServer: AUREON-OS\r\nConnection: close\r\nContent-Type: ");
    page_add(&h, type);
    format_dec_u64(number, sizeof number, size);
    page_add(&h, "\r\nContent-Length: ");
    page_add(&h, number);
    page_add(&h, "\r\n\r\n");
    if (tcp_send(connection, h.data, h.size, HTTPD_TIMEOUT_MS) == TCP_OK && !head_only &&
        size > 0) {
        (void)tcp_send(connection, body, size, HTTPD_TIMEOUT_MS);
    }
    kfree(h.data);
}

static void httpd_error(int connection, unsigned int status, bool head_only)
{
    struct page page = {0};
    char number[FORMAT_DEC_U64_BUFFER_SIZE];
    format_dec_u64(number, sizeof number, status);
    page_add(&page, "<!DOCTYPE html>\n<title>");
    page_add(&page, number);
    page_add(&page, "</title>\n<h1>");
    page_add(&page, number);
    page_add(&page, " ");
    page_add(&page, http_reason(status));
    page_add(&page, "</h1>\n");
    httpd_respond(connection, status, "text/html", page.data, page.size, head_only);
    kfree(page.data);
}

/* Answer one request; returns the status, with the bytes sent in *sent. */
static unsigned int httpd_serve(int connection, const char *root, struct http_request *request,
                                size_t *sent)
{
    char buffer[HTTPD_REQUEST_MAX];
    size_t used = 0;
    enum http_head parsed = HTTP_HEAD_INCOMPLETE;
    while (parsed == HTTP_HEAD_INCOMPLETE && used < sizeof buffer) {
        const long n =
            tcp_receive(connection, buffer + used, sizeof buffer - used, HTTPD_TIMEOUT_MS);
        if (n <= 0) {
            break;
        }
        used += (size_t)n;
        parsed = http_parse_request(buffer, used, request);
    }
    *sent = 0;
    if (parsed != HTTP_HEAD_DONE) {
        request->method[0] = request->path[0] = '\0'; /* maybe half read: not logged */
        const unsigned int status = used == sizeof buffer ? 413 : 400;
        httpd_error(connection, status, false);
        return status;
    }
    const bool head_only = strcmp(request->method, "HEAD") == 0;
    if (!head_only && strcmp(request->method, "GET") != 0) {
        httpd_error(connection, 405, false);
        return 405;
    }
    char path[PATH_MAX_LENGTH + 1];
    const char *typed = request->path[1] != '\0' ? request->path + 1 : ".";
    if (!path_resolve(root, typed, path, sizeof path) || !path_within(path, root)) {
        httpd_error(connection, 403, head_only);
        return 403;
    }
    struct vfs_stat stat;
    if (vfs_stat(path, &stat) != VFS_OK) {
        httpd_error(connection, 404, head_only);
        return 404;
    }
    if (stat.directory) {
        char index[PATH_MAX_LENGTH + 1];
        struct vfs_stat index_stat;
        if (path_resolve(path, "index.html", index, sizeof index) &&
            vfs_stat(index, &index_stat) == VFS_OK && !index_stat.directory) {
            memcpy(path, index, strlen(index) + 1);
            stat = index_stat;
        }
    }
    if (stat.directory) {
        struct page page = {0};
        const size_t length = strlen(request->path);
        page_add(&page, "<!DOCTYPE html>\n<title>Index of ");
        page_add_escaped(&page, request->path);
        page_add(&page, "</title>\n<h1>Index of ");
        page_add_escaped(&page, request->path);
        page_add(&page, "</h1>\n<ul>\n");
        char base[HTTP_PATH_MAX + 2];
        memcpy(base, request->path, length + 1);
        if (length == 0 || base[length - 1] != '/') {
            base[length] = '/';
            base[length + 1] = '\0';
        }
        struct listing_page l = {&page, base};
        (void)vfs_list(path, add_listing_entry, &l);
        page_add(&page, "</ul>\n<p>AUREON OS httpd</p>\n");
        httpd_respond(connection, 200, "text/html", page.data, page.size, head_only);
        *sent = page.size;
        kfree(page.data);
        return 200;
    }
    void *data;
    size_t size;
    if (vfs_read_all(path, &data, &size) != VFS_OK) {
        httpd_error(connection, 500, head_only);
        return 500;
    }
    httpd_respond(connection, 200, http_content_type(path), data, size, head_only);
    *sent = size;
    kfree(data);
    return 200;
}

static void command_httpd(size_t argc, char **argv)
{
    char root[PATH_MAX_LENGTH + 1];
    uint64_t port = 80;
    if (!resolve(argv[0], argc > 1 ? argv[1] : "/", root) ||
        (argc > 2 && !number_argument(argv[0], argv[2], &port))) {
        return;
    }
    struct vfs_stat stat;
    if (vfs_stat(root, &stat) != VFS_OK || !stat.directory) {
        console_write("httpd: ");
        console_write(root);
        console_write(": not a directory\n");
        return;
    }
    if (port == 0 || port > 65535) {
        console_write("httpd: the port is 1 to 65535\n");
        return;
    }
    const int listener = tcp_listen((uint16_t)port);
    if (listener < 0) {
        console_write("httpd: ");
        console_write(tcp_error_name(listener));
        console_putc('\n');
        return;
    }
    console_write("httpd: serving ");
    console_write(root);
    console_write(" on port ");
    write_dec(port);
    console_write(" (Ctrl+C stops)\n");
    unsigned long served = 0;
    while (!interrupted()) {
        const int connection = tcp_accept(listener, 200);
        if (connection < 0) {
            continue;
        }
        struct http_request request = {0};
        size_t sent;
        const unsigned int status = httpd_serve(connection, root, &request, &sent);
        tcp_close(connection);
        served++;
        console_write("httpd: ");
        write_dec(status);
        console_putc(' ');
        console_write(request.method[0] != '\0' ? request.method : "-");
        console_putc(' ');
        console_write(request.path[0] != '\0' ? request.path : "-");
        console_write(" (");
        write_dec(sent);
        console_write(" bytes)\n");
    }
    tcp_close(listener);
    console_write("httpd: stopped after ");
    write_dec(served);
    console_write(served == 1 ? " request\n" : " requests\n");
}

/* Fetch `url` over a connection already open, into a kmalloc()ed buffer.
 * NULL (reported) on failure. */
static uint8_t *http_fetch(int connection, const struct http_url *url, size_t *body_start,
                           size_t *total, unsigned int *status)
{
    char request[HTTP_PATH_MAX + HTTP_HOST_MAX + 200];
    const size_t length = http_build_request(request, sizeof request, url);
    int error = tcp_send(connection, request, length, 5000);
    if (error != TCP_OK) {
        console_write("wget: sending the request: ");
        console_write(tcp_error_name(error));
        console_putc('\n');
        return NULL;
    }
    size_t capacity = 16384, size = 0;
    uint8_t *data = kmalloc(capacity);
    struct http_response response = {0};
    bool head_done = false;
    while (data != NULL) {
        if (size == capacity) {
            if (capacity >= VFS_READ_MAX) {
                console_write("wget: the file is larger than 8 MiB\n");
                kfree(data);
                return NULL;
            }
            uint8_t *bigger = kmalloc(capacity * 2);
            if (bigger != NULL) {
                for (size_t i = 0; i < size; i++) {
                    bigger[i] = data[i];
                }
            }
            kfree(data);
            data = bigger;
            capacity *= 2;
            continue;
        }
        const long n = tcp_receive(connection, data + size, capacity - size, 10000);
        if (n < 0) {
            console_write("wget: receiving: ");
            console_write(tcp_error_name((int)n));
            console_putc('\n');
            kfree(data);
            return NULL;
        }
        if (n == 0) {
            break;
        }
        size += (size_t)n;
        if (!head_done) {
            const enum http_head head = http_parse_head((const char *)data, size, &response);
            if (head == HTTP_HEAD_BAD) {
                console_write("wget: not an HTTP response\n");
                kfree(data);
                return NULL;
            }
            head_done = head == HTTP_HEAD_DONE;
        }
        /* Done when Content-Length bytes are in, even if the server keeps
         * the connection open. */
        if (head_done && response.content_length >= 0 &&
            size - response.head_size >= (size_t)response.content_length) {
            break;
        }
    }
    if (data == NULL) {
        console_write("wget: out of memory\n");
        return NULL;
    }
    if (!head_done) {
        console_write("wget: the connection closed before the response\n");
        kfree(data);
        return NULL;
    }
    if (response.chunked) {
        console_write("wget: chunked transfer encoding is not supported\n");
        kfree(data);
        return NULL;
    }
    if (response.content_length >= 0 &&
        size - response.head_size < (size_t)response.content_length) {
        console_write("wget: the connection closed early\n");
        kfree(data);
        return NULL;
    }
    *body_start = response.head_size;
    *total =
        response.content_length >= 0 ? response.head_size + (size_t)response.content_length : size;
    *status = response.status;
    return data;
}

static void command_wget(size_t argc, char **argv)
{
    if (!need_args(argc, 1, argv[0], "url [file]")) {
        return;
    }
    static struct http_url url;
    if (!http_parse_url(argv[1], &url)) {
        console_write("wget: not an http:// URL: ");
        console_write(argv[1]);
        console_putc('\n');
        return;
    }
    char name[PATH_MAX_LENGTH + 1];
    char path[PATH_MAX_LENGTH + 1];
    default_file_name(url.path, name, sizeof name);
    if (!resolve(argv[0], argc > 2 ? argv[2] : name, path)) {
        return;
    }
    /* Into a directory: under the URL's file name. */
    struct vfs_stat st;
    if (vfs_stat(path, &st) == VFS_OK && st.directory) {
        char inside[PATH_MAX_LENGTH + 1];
        if (!path_resolve(path, name, inside, sizeof inside)) {
            console_write("wget: path too long\n");
            return;
        }
        for (size_t i = 0; i < sizeof path; i++) {
            path[i] = inside[i];
            if (inside[i] == '\0') {
                break;
            }
        }
    }
    net_ip ip;
    if (!lookup(argv[0], url.host, 0, DNS_PORT, &ip)) {
        return;
    }
    console_write("connecting to ");
    write_ip(ip);
    console_putc(':');
    write_dec(url.port);
    console_putc('\n');
    const int connection = tcp_connect(ip, url.port, 5000);
    if (connection < 0) {
        console_write("wget: ");
        console_write(tcp_error_name(connection));
        console_putc('\n');
        return;
    }
    size_t body, total;
    unsigned int status;
    uint8_t *data = http_fetch(connection, &url, &body, &total, &status);
    tcp_close(connection);
    if (data == NULL) {
        return;
    }
    console_write("HTTP ");
    write_dec(status);
    if (status != 200) {
        console_write(": nothing saved\n");
        kfree(data);
        return;
    }
    const enum vfs_error error = vfs_write(path, data + body, total - body, false);
    kfree(data);
    if (error != VFS_OK) {
        console_putc('\n');
        fs_error(argv[0], path, error);
        return;
    }
    console_write(", ");
    write_dec(total - body);
    console_write(" bytes saved to ");
    console_write(path);
    console_putc('\n');
}

static enum vfs_error crc(const char *path)
{
    void *data;
    size_t size;
    const enum vfs_error error = vfs_read_all(path, &data, &size);
    if (error != VFS_OK) {
        return error;
    }
    const uint32_t value = crc32_update(0, data, size);
    kfree(data);
    static const char hex[] = "0123456789abcdef";
    char text[9];
    for (int i = 0; i < 8; i++) {
        text[i] = hex[(value >> (28 - 4 * i)) & 15];
    }
    text[8] = '\0';
    console_write(text);
    console_write("  ");
    write_dec(size);
    console_write("  ");
    console_write(path);
    console_putc('\n');
    return VFS_OK;
}

static void command_crc32(size_t argc, char **argv)
{
    if (need_args(argc, 1, argv[0], "file ...")) {
        for_each_path(argc, argv, crc);
    }
}

/* "digest  path", as sha256sum writes it. */
static enum vfs_error sha(const char *path)
{
    void *data;
    size_t size;
    const enum vfs_error error = vfs_read_all(path, &data, &size);
    if (error != VFS_OK) {
        return error;
    }
    char hex[SHA256_HEX_SIZE];
    sha256_hex(data, size, hex);
    kfree(data);
    console_write(hex);
    console_write("  ");
    console_write(path);
    console_putc('\n');
    return VFS_OK;
}

static void command_sha256(size_t argc, char **argv)
{
    if (need_args(argc, 1, argv[0], "file ...")) {
        for_each_path(argc, argv, sha);
    }
}

#define BASE64_LINE 76 /* characters per line, as MIME has them */

/* base64 file: the file encoded, in lines. base64 -d file [out]: decoded,
 * shown or (bytes exactly, NULs too) written to `out`. */
static void command_base64(size_t argc, char **argv)
{
    const bool decode = argc > 1 && strcmp(argv[1], "-d") == 0;
    char path[PATH_MAX_LENGTH + 1];
    char out_path[PATH_MAX_LENGTH + 1];
    if (decode ? argc != 3 && argc != 4 : argc != 2) {
        console_write("usage: base64 [-d] file [out]\n");
        return;
    }
    if (decode && argc == 4 && !resolve(argv[0], argv[3], out_path)) {
        return;
    }
    const char *typed = argv[decode ? 2 : 1];
    if (!resolve(argv[0], typed, path)) {
        return;
    }
    void *data;
    size_t size;
    const enum vfs_error error = vfs_read_all(path, &data, &size);
    if (error != VFS_OK) {
        fs_error(argv[0], typed, error);
        return;
    }
    const size_t out_size = decode ? size / 4 * 3 + 3 : base64_encoded_size(size);
    char *out = kmalloc(out_size + 1);
    if (out == NULL) {
        console_write("base64: out of memory\n");
        kfree(data);
        return;
    }
    if (decode) {
        size_t written;
        if (!base64_decode(data, size, out, &written)) {
            console_write("base64: not valid base64\n");
        } else if (argc == 4) {
            const enum vfs_error e = vfs_write(out_path, out, written, false);
            if (e != VFS_OK) {
                fs_error(argv[0], argv[3], e);
            }
        } else {
            write_text(out, written);
        }
    } else {
        base64_encode(data, size, out);
        for (size_t at = 0; at < out_size; at += BASE64_LINE) {
            write_text(out + at, out_size - at < BASE64_LINE ? out_size - at : BASE64_LINE);
        }
    }
    kfree(out);
    kfree(data);
}

static void command_host(size_t argc, char **argv)
{
    if (!need_args(argc, 1, argv[0], "name [server[:port]]")) {
        return;
    }
    net_ip server = 0;
    uint64_t port = DNS_PORT;
    if (argc > 2) {
        char text[NET_IP_TEXT_SIZE];
        size_t n = 0;
        const char *s = argv[2];
        while (s[n] != '\0' && s[n] != ':' && n < sizeof text - 1) {
            text[n] = s[n];
            n++;
        }
        text[n] = '\0';
        if (!net_parse_ip(text, &server) ||
            (s[n] == ':' && (!parse_number(s + n + 1, &port) || port == 0 || port > 65535)) ||
            (s[n] != ':' && s[n] != '\0')) {
            console_write("host: the server must be an address, with an optional :port\n");
            return;
        }
    }
    net_ip ip;
    if (lookup(argv[0], argv[1], server, (uint16_t)port, &ip)) {
        console_write(argv[1]);
        console_write(" has address ");
        write_ip(ip);
        console_putc('\n');
    }
}

static void command_ping(size_t argc, char **argv)
{
    net_ip ip;
    uint64_t count = 4;
    if (!need_args(argc, 1, argv[0], "host [count]")) {
        return;
    }
    if (argc > 2 && (!parse_number(argv[2], &count) || count == 0 || count > 100)) {
        console_write("ping: the count must be 1 to 100\n");
        return;
    }
    if (!lookup(argv[0], argv[1], 0, DNS_PORT, &ip)) {
        return;
    }
    uint64_t received = 0;
    for (uint64_t i = 1; i <= count; i++) {
        uint64_t rtt;
        uint8_t ttl;
        const uint64_t started = pit_ticks();
        if (net_ping(ip, (uint16_t)i, 2000, &rtt, &ttl)) {
            received++;
            console_write("reply from ");
            write_ip(ip);
            console_write(": seq=");
            write_dec(i);
            console_write(" ttl=");
            write_dec(ttl);
            console_write(" time=");
            write_dec(rtt);
            console_write(" ms\n");
        } else {
            console_write("no reply: seq=");
            write_dec(i);
            console_putc('\n');
        }
        /* One a second. */
        const uint64_t waited = pit_ticks() - started;
        if (i < count && waited < 100) {
            sched_sleep(100 - waited);
        }
    }
    write_dec(count);
    console_write(" sent, ");
    write_dec(received);
    console_write(" received\n");
}

static void command_disk(size_t argc, char **argv)
{
    (void)argc;
    (void)argv;
    if (block_count() == 0) {
        console_write("no disk\n");
        return;
    }
    struct ahci_disk_info info;
    const bool ahci = ahci_disk(&info);
    for (size_t i = ahci ? 1 : 0; i < block_count(); i++) {
        const struct block_device *d = block_at(i);
        console_write(d->name);
        console_write(": \"");
        console_write(d->model);
        console_write("\", ");
        write_dec(d->sectors);
        console_write(" sectors of 512 bytes, ");
        write_dec(d->sectors / 2048);
        console_write(" MiB\n");
    }
    if (!ahci) {
        return;
    }
    console_putc('"');
    console_write(info.model);
    console_write("\" on AHCI port ");
    write_dec(info.port);
    console_write(": ");
    write_dec(info.sectors);
    console_write(" sectors of 512 bytes, ");
    write_dec(info.sectors * AHCI_SECTOR_SIZE / 1024 / 1024);
    console_write(" MiB\n");
    write_dec(ahci_interrupt_count());
    console_write(" interrupts, ");
    write_dec(ahci_error_count());
    console_write(" failed commands\n");
}

/* chmod bits file ...: three or four octal digits (see kernel/vfs.h). */
static void command_chmod(size_t argc, char **argv)
{
    unsigned int mode = 0;
    size_t digits = 0;
    if (argc > 1) {
        for (; argv[1][digits] >= '0' && argv[1][digits] <= '7' && digits < 5; digits++) {
            mode = mode * 8 + (unsigned int)(argv[1][digits] - '0');
        }
    }
    if (argc < 3 || digits < 3 || digits > 4 || argv[1][digits] != '\0') {
        console_write("usage: chmod bits file ..., such as chmod 600 notes.txt\n");
        return;
    }
    for (size_t i = 2; i < argc; i++) {
        char path[PATH_MAX_LENGTH + 1];
        if (resolve(argv[0], argv[i], path)) {
            const enum vfs_error error = vfs_chmod(path, (uint16_t)mode);
            if (error != VFS_OK) {
                fs_error(argv[0], argv[i], error);
            }
        }
    }
}

static void command_chown(size_t argc, char **argv)
{
    uint32_t uid = 0;
    if (!need_args(argc, 2, argv[0], "user file ...") || !need_root(argv[0])) {
        return;
    }
    if (strcmp(argv[1], "root") != 0 && !users_find(argv[1], &uid)) {
        console_write("chown: no user ");
        console_write(argv[1]);
        console_putc('\n');
        return;
    }
    for (size_t i = 2; i < argc; i++) {
        char path[PATH_MAX_LENGTH + 1];
        if (resolve(argv[0], argv[i], path)) {
            const enum vfs_error error = vfs_chown(path, uid);
            if (error != VFS_OK) {
                fs_error(argv[0], argv[i], error);
            }
        }
    }
}

static void command_whoami(size_t argc, char **argv)
{
    (void)argc;
    (void)argv;
    char name[ACCOUNT_NAME_MAX + 1];
    users_name(sched_current_uid(), name);
    console_write(name);
    console_putc('\n');
}

static void command_users(size_t argc, char **argv)
{
    (void)argc;
    (void)argv;
    users_command_list();
}

static void command_passwd(size_t argc, char **argv)
{
    users_command_passwd(argc > 1 ? argv[1] : NULL, wait_for_char);
}

static void command_adduser(size_t argc, char **argv)
{
    if (need_args(argc, 1, argv[0], "name") && need_root(argv[0])) {
        users_command_add(argv[1], wait_for_char);
    }
}

static void command_deluser(size_t argc, char **argv)
{
    if (need_args(argc, 1, argv[0], "name") && need_root(argv[0])) {
        users_command_remove(argv[1]);
    }
}

/* login [user] and logout: only noted here. The change is made by
 * shell_run(), once the whole line has run: a script's remaining lines
 * must not run as the next user. */
static bool login_wanted;
static char login_name[ACCOUNT_NAME_MAX + 1]; /* "": ask */

static void command_login(size_t argc, char **argv)
{
    if (!users_exist()) {
        console_write(argv[0]);
        console_write(": there are no accounts; give root a password first: passwd\n");
        return;
    }
    login_name[0] = '\0';
    if (argc > 1) {
        uint32_t uid;
        if (!users_find(argv[1], &uid)) {
            console_write("login: no user ");
            console_write(argv[1]);
            console_putc('\n');
            return;
        }
        memcpy(login_name, argv[1], strlen(argv[1]) + 1);
    }
    login_wanted = true;
}

static const struct command commands[] = {
    {"help", "", "list the commands", 0, command_help, false},
    {"echo", "[text ...]", "print the arguments", SHELL_ARGS_MAX, command_echo, true},
    {"version", "", "print the kernel version", 0, command_version, false},
    {"uptime", "", "time since the timer started", 0, command_uptime, false},
    {"mem", "", "physical memory and heap use", 0, command_mem, false},
    {"stats", "", "interrupt and keyboard counters", 0, command_stats, false},
    {"pci", "", "list the PCI devices found at boot", 0, command_pci, false},
    {"cpu", "", "the processor: vendor, model, features", 0, command_cpu, false},
    {"battery", "", "the battery's charge, from ACPI", 0, command_battery, false},
    {"timezone", "[zone]", "show or set the time zone (sofia, utc, +2...)", 1, command_timezone,
     false},
    {"date", "", "the local date and time", 0, command_date, false},
    {"cal", "[month [year]]", "a month's calendar", 2, command_cal, false},
    {"history", "", "the lines typed so far", 0, command_history, false},
    {"ls", "[-l] [path]", "list a directory (-l: owners, permissions)", 2, command_ls, false},
    {"chmod", "bits file ...", "who may use files: 600, 644, 755...", SHELL_ARGS_MAX, command_chmod,
     false},
    {"chown", "user file ...", "give files to a user", SHELL_ARGS_MAX, command_chown, false},
    {"whoami", "", "the user logged in", 0, command_whoami, false},
    {"users", "", "the user accounts", 0, command_users, false},
    {"passwd", "[user]", "set a password", 1, command_passwd, false},
    {"adduser", "name", "make a user account", 1, command_adduser, false},
    {"deluser", "name", "remove a user account", 1, command_deluser, false},
    {"login", "[user]", "become another user", 1, command_login, false},
    {"logout", "", "leave, for the next user", 0, command_login, false},
    {"cd", "[path]", "change directory (to / without one)", 1, command_cd, false},
    {"pwd", "", "print the current directory", 0, command_pwd, false},
    {"mkdir", "dir ...", "make directories", SHELL_ARGS_MAX, command_mkdir, false},
    {"touch", "file ...", "make empty files", SHELL_ARGS_MAX, command_touch, false},
    {"cat", "file ...", "print files", SHELL_ARGS_MAX, command_cat, false},
    {"write", "file text", "replace a file's text", SHELL_ARGS_MAX, command_write, false},
    {"append", "file text", "add a line to a file", SHELL_ARGS_MAX, command_append, false},
    {"cp", "from to", "copy a file", 2, command_cp, false},
    {"mv", "from to", "move or rename a file", 2, command_mv, false},
    {"head", "[-n N] file", "the first lines of a file", 3, command_head, false},
    {"tail", "[-n N] file", "the last lines of a file", 3, command_tail, false},
    {"wc", "file ...", "count lines, words and bytes", SHELL_ARGS_MAX, command_wc, false},
    {"grep", "[-i] text file ...", "lines that contain the text", SHELL_ARGS_MAX, command_grep,
     false},
    {"sort", "[-rnf] file", "lines in order", SHELL_ARGS_MAX, command_sort, false},
    {"uniq", "[-ci] file", "drop repeated lines", SHELL_ARGS_MAX, command_uniq, false},
    {"nl", "file", "lines with numbers", 1, command_nl, false},
    {"rev", "file", "each line backwards", 1, command_rev, false},
    {"tee", "file", "save a pipe's text, and pass it on", 2, command_tee, false},
    {"seq", "[first] last", "count from first to last", 2, command_seq, false},
    {"diff", "file1 file2", "lines that differ between files", 2, command_diff, false},
    {"hexdump", "file ...", "bytes in hex and ASCII", SHELL_ARGS_MAX, command_hexdump, false},
    {"edit", "file", "edit a file on the full screen", 1, command_edit, false},
    {"rmdir", "directory ...", "remove empty directories", SHELL_ARGS_MAX, command_rmdir, false},
    {"rename", "from to", "rename a file or directory (as mv)", 2, command_mv, false},
    {"rm", "path ...", "remove files and empty directories", SHELL_ARGS_MAX, command_rm, false},
    {"ps", "", "list the threads", 0, command_ps, false},
    {"top", "", "threads and their CPU use, live", 0, command_top, false},
    {"waitpid", "id", "wait for a program and show its exit status", 1, command_waitpid, false},
    {"kill", "id", "end a thread", 1, command_kill, false},
    {"sleep", "seconds", "wait (with & : in the background)", 1, command_sleep, true},
    {"primes", "limit", "count primes, to keep the CPU busy", 1, command_primes, true},
    {"set", "[name value ...]", "set a variable, used as $name", SHELL_ARGS_MAX, command_set,
     false},
    {"unset", "name ...", "forget variables", SHELL_ARGS_MAX, command_unset, false},
    {"time", "command ...", "how long a command takes", SHELL_ARGS_MAX, command_time, false},
    {"which", "name ...", "what a name runs", SHELL_ARGS_MAX, command_which, false},
    {"neofetch", "", "the system at a glance, with a logo", 0, command_neofetch, false},
    {"desktop", "", "the graphical desktop: icons, files, games", 0, command_desktop, false},
    {"alias", "[name command ...]", "a short name for a command", SHELL_ARGS_MAX, command_alias,
     false},
    {"unalias", "name ...", "forget aliases", SHELL_ARGS_MAX, command_unalias, false},
    {"find", "[dir] [-name pattern]", "files under a directory", 5, command_find, false},
    {"run", "file [args ...]", "run a file's lines as commands", SHELL_ARGS_MAX, command_run,
     false},
    {"calc", "expression", "integer arithmetic, as in C", SHELL_ARGS_MAX, command_calc, false},
    {"disk", "", "the disks, SATA and NVMe", 0, command_disk, false},
    {"mount", "", "mount the disk's FAT volume at /disk", 0, command_mount, false},
    {"checkfs", "[-f]", "check the disk's filesystem (-f: fix)", 1, command_checkfs, false},
    {"umount", "", "unmount the disk from /disk", 0, command_umount, false},
    {"mounts", "", "what is mounted where", 0, command_mounts, false},
    {"install", "", "make the disk boot AUREON OS by itself", 0, command_install, false},
    {"format", "disk [label]", "erase the disk: new FAT32", 2, command_format, false},
    {"df", "", "space used and free", 0, command_df, false},
    {"ifconfig", "", "the network card and addresses", 0, command_ifconfig, false},
    {"udp-send", "host port text ...", "send a UDP datagram, show a reply", SHELL_ARGS_MAX,
     command_udp_send, false},
    {"udp-listen", "port [seconds]", "show the UDP datagrams to a port", 2, command_udp_listen,
     false},
    {"nc", "host port [line ...]", "talk to a TCP server", SHELL_ARGS_MAX, command_nc, false},
    {"netstat", "", "network counters, connections and the ARP cache", 0, command_netstat, false},
    {"ping", "host [count]", "send ICMP echo requests", 2, command_ping, false},
    {"host", "name [server]", "look a name up in DNS", 2, command_host, false},
    {"wget", "url [file]", "download a file over HTTP", 2, command_wget, false},
    {"sha256", "file ...", "SHA-256 digests of files", SHELL_ARGS_MAX, command_sha256, false},
    {"base64", "[-d] file [out]", "encode a file as text, or decode it", 3, command_base64, false},
    {"httpd", "[dir] [port]", "serve files over HTTP", 2, command_httpd, false},
    {"crc32", "file ...", "CRC-32 and size of files", SHELL_ARGS_MAX, command_crc32, false},
    {"color", "[name]", "the text color (default, red, green, ...)", 1, command_color, false},
    {"clear", "", "clear the screen", 0, command_clear, false},
    {"about", "", "about this system", 0, command_about, false},
    {"reboot", "", "restart the computer", 0, command_reboot, false},
    {"shutdown", "", "power the computer off", 0, command_shutdown, false},
};

#define COMMAND_COUNT (sizeof commands / sizeof commands[0])

static size_t command_total(void)
{
    return COMMAND_COUNT;
}

/* Width of the "name usage" column in help. */
#define HELP_COLUMN 18

static void command_help(size_t argc, char **argv)
{
    (void)argc;
    (void)argv;
    for (size_t i = 0; i < COMMAND_COUNT; i++) {
        size_t width = 2;
        console_write("  " COLOR_NAME);
        console_write(commands[i].name);
        console_write(COLOR_RESET);
        width += strlen(commands[i].name);
        if (commands[i].usage[0] != '\0') {
            console_write(" " COLOR_DIM);
            console_write(commands[i].usage);
            console_write(COLOR_RESET);
            width += 1 + strlen(commands[i].usage);
        }
        do {
            console_putc(' ');
            width++;
        } while (width < HELP_COLUMN);
        console_write(commands[i].summary);
        console_putc('\n');
    }
    console_write("\n  PageUp and PageDown, or the mouse wheel, scroll back through this list\n");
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

/* A command run in its own thread: a copy of its arguments. */
struct job {
    const struct command *command;
    size_t argc;
    char *argv[SHELL_ARGS_MAX + 1];
    char text[LINE_EDITOR_MAX + 1];
};

static void run_job(void *argument)
{
    struct job *job = argument;
    job->command->run(job->argc, job->argv);
    kfree(job);
}

/* A job ended by force: free its arguments in its place. */
static void release_job(void *argument)
{
    kfree(argument);
}

static void start_job(const struct command *command, size_t argc, char **argv)
{
    struct job *job = kmalloc(sizeof *job);
    if (job == NULL) {
        console_write("out of memory\n");
        return;
    }
    job->command = command;
    job->argc = argc;
    size_t used = 0;
    for (size_t i = 0; i < argc; i++) {
        job->argv[i] = &job->text[used];
        for (const char *c = argv[i];; c++) {
            job->text[used++] = *c;
            if (*c == '\0') {
                break;
            }
        }
    }
    job->argv[argc] = NULL;
    const uint32_t id = sched_spawn_owned(command->name, run_job, job, release_job);
    if (id == 0) {
        kfree(job);
        console_write("cannot start a thread: too many running\n");
        return;
    }
    char number[FORMAT_DEC_U64_BUFFER_SIZE];
    format_dec_u64(number, sizeof number, id);
    console_write("[");
    console_write(number);
    console_write("] ");
    console_write(command->name);
    console_write(" started in the background\n");
}

/* Wait for program `id` to end; Ctrl+C (on the keyboard, or typed on the
 * serial port) asks it to. */
static void wait_foreground(uint32_t id)
{
    bool asked = false;
    for (;;) { /* woken by its end, or by a key: kernel/waitq.h */
        sched_wait_also_ended();
        wait_prepare(&input_wait);
        if (!sched_alive(id)) {
            break;
        }
        if (interrupted() && !asked) {
            console_write("^C\n");
            sched_request_exit(id);
            asked = true;
            program_stopped = true;
        }
        wait_sleep(WAIT_FOREVER);
    }
    sched_wait_also_ended_finish();
    wait_finish(&input_wait);
    int status;
    set_last_status(process_exit_status(id, &status) ? status : PROCESS_STATUS_INTERRUPT);
}

/* waitpid id: wait for a program (one started with &) to end, and say how
 * it did. Ctrl+C stops the waiting, not the program. */
static void command_waitpid(size_t argc, char **argv)
{
    uint64_t id;
    if (!need_args(argc, 1, argv[0], "id") || !number_argument(argv[0], argv[1], &id)) {
        return;
    }
    if (id == 0 || id > UINT32_MAX || id == sched_current_id()) {
        console_write("waitpid: not a program's id\n");
        return;
    }
    for (;;) {
        sched_wait_also_ended();
        wait_prepare(&input_wait);
        const bool ended = !sched_alive((uint32_t)id);
        const bool stop = !ended && interrupted();
        if (ended || stop) {
            sched_wait_also_ended_finish();
            wait_finish(&input_wait);
            if (stop) {
                console_write("^C\n");
                return;
            }
            break;
        }
        wait_sleep(WAIT_FOREVER);
    }
    int status;
    console_write("process ");
    write_dec(id);
    if (!process_exit_status((uint32_t)id, &status)) {
        console_write(" is not running, and has no exit status (not a program, or killed)\n");
        return;
    }
    set_last_status(status);
    console_write(" exited with status ");
    console_write(last_status);
    console_write(status == PROCESS_STATUS_FAULT       ? " (a fault)\n"
                  : status == PROCESS_STATUS_INTERRUPT ? " (Ctrl+C)\n"
                  : status == PROCESS_STATUS_KILLED    ? " (killed)\n"
                                                       : "\n");
}

/*
 * Run the program file named by argv[0]: a path if it has a '/', otherwise
 * a name in /bin. False if there is no such file.
 */
static bool run_program(size_t argc, char **argv, bool background)
{
    bool has_slash = false;
    for (const char *c = argv[0]; *c != '\0'; c++) {
        has_slash |= *c == '/';
    }
    char path[PATH_MAX_LENGTH + 1];
    if (!path_resolve(has_slash ? cwd : "/bin", argv[0], path, sizeof path)) {
        return false;
    }
    struct vfs_stat st;
    if (vfs_stat(path, &st) != VFS_OK || st.directory) {
        return false;
    }
    void *data;
    size_t size;
    const enum vfs_error read_error = vfs_read_all(path, &data, &size);
    if (read_error != VFS_OK) {
        fs_error(argv[0], argv[0], read_error);
        return true;
    }
    /* The thread is named after the file. */
    const char *name = argv[0];
    for (const char *c = argv[0]; *c != '\0'; c++) {
        if (*c == '/' && c[1] != '\0') {
            name = c + 1;
        }
    }
    const char *error;
    char *envp[PROCESS_ENVC_MAX];
    const size_t envc = environment(envp, PROCESS_ENVC_MAX);
    const uint32_t id = process_spawn(name, data, size, argc, argv, envc, envp, NULL, NULL, &error);
    free_environment(envp, envc);
    kfree(data);
    if (id == 0) {
        console_write(argv[0]);
        console_write(": cannot run: ");
        console_write(error);
        console_putc('\n');
        return true;
    }
    if (background) {
        char number[FORMAT_DEC_U64_BUFFER_SIZE];
        format_dec_u64(number, sizeof number, id);
        console_write("[");
        console_write(number);
        console_write("] ");
        console_write(name);
        console_write(" started in the background\n");
        return true;
    }
    wait_foreground(id);
    return true;
}

/*
 * Take a redirection off the end of argv: "> file" or ">> file" (also
 * written ">file"). Returns false (after a message) if it is malformed;
 * otherwise *target is the typed file, or NULL if there is none.
 */
static bool take_redirection(size_t *argc, char **argv, const char **target, bool *append)
{
    *target = NULL;
    for (size_t i = 1; i < *argc; i++) {
        if (argv[i][0] != '>') {
            continue;
        }
        *append = argv[i][1] == '>';
        const char *rest = argv[i] + (*append ? 2 : 1);
        const size_t end = *rest != '\0' ? i + 1 : i + 2;
        *target = *rest != '\0' ? rest : i + 1 < *argc ? argv[i + 1] : NULL;
        if (*target == NULL || end != *argc || (*target)[0] == '>') {
            console_write("error: > needs one file name, at the end of the line\n");
            return false;
        }
        *argc = i;
        return true;
    }
    return true;
}

#define REDIRECT_MAX (256u * 1024u) /* bytes of output a > file keeps */

/* Run argv as a command or a program, in the background if asked. */
static void run_line(size_t argc, char **argv, bool background)
{
    const struct command *command = find_command(argv[0]);
    if (command == NULL && run_program(argc, argv, background)) {
        return;
    }
    if (command == NULL) {
        set_last_status(127);
        console_write("unknown command: ");
        console_write(argv[0]);
        console_write(" (type 'help' for a list)\n");
        return;
    }
    if (background && !command->background) {
        console_write(command->name);
        console_write(": cannot run in the background\n");
        return;
    }
    if (argc - 1 > command->max_args) {
        console_write(command->name);
        console_write(": too many arguments\n");
        return;
    }
    if (background) {
        start_job(command, argc, argv);
        return;
    }
    command->run(argc, argv);
}

/* Run argv with its output kept in a new kmalloc()ed buffer (NULL if out
 * of memory, after a message). */
static char *run_captured(size_t argc, char **argv, size_t *size, bool *overflow)
{
    char *output = kmalloc(REDIRECT_MAX);
    if (output == NULL) {
        console_write("error: out of memory for the output\n");
        return NULL;
    }
    console_capture_begin(output, REDIRECT_MAX);
    run_line(argc, argv, false);
    *size = console_capture_end(overflow);
    return output;
}

/*
 * Run "a ... | b ... | c ...": each command's output goes into a file whose
 * name is added as the next command's last argument, so every command that
 * reads files (cat, grep, wc, head, tail, sort, ...) reads a pipe. The last
 * may write to a file with > or >>.
 */
static void run_pipeline(size_t argc, char **argv, const char *redirect, bool append)
{
    /* Where each stage leaves its output for the next: in a directory where
     * no other user can put or read files. */
    char pipe_files[2][USERS_HOME_SIZE + 8];
    for (size_t i = 0; i < 2; i++) {
        users_run_directory(pipe_files[i]);
        memcpy(pipe_files[i] + strlen(pipe_files[i]), i == 0 ? "/.pipe0" : "/.pipe1", 8);
    }
    size_t start = 0;
    const char *input = NULL;
    for (unsigned int stage = 0;; stage++) {
        size_t end = start;
        while (end < argc && strcmp(argv[end], "|") != 0) {
            end++;
        }
        const bool last = end == argc;
        /* The input's name goes where the "|" (or the terminator) was. */
        size_t stage_argc = end - start;
        if (input != NULL) {
            argv[end] = (char *)input;
            stage_argc++;
        }
        if (last && redirect == NULL) {
            run_line(stage_argc, argv + start, false);
            break;
        }
        size_t size;
        bool overflow;
        char *output = run_captured(stage_argc, argv + start, &size, &overflow);
        if (output == NULL) {
            break;
        }
        char path[PATH_MAX_LENGTH + 1];
        const char *target = last ? redirect : pipe_files[stage % 2];
        enum vfs_error error = VFS_OK;
        if (!last || resolve("shell", redirect, path)) {
            error = vfs_write(last ? path : target, output, size, last && append);
        }
        kfree(output);
        if (error != VFS_OK) {
            fs_error("shell", target, error);
            break;
        }
        if (overflow) {
            console_write("shell: output cut off at 256 KiB\n");
        }
        if (last) {
            break;
        }
        input = pipe_files[stage % 2];
        start = end + 1;
    }
    for (size_t i = 0; i < 2 && input != NULL; i++) {
        (void)vfs_remove(pipe_files[i], "/");
    }
}

/* Wildcards in arguments: "*.txt" becomes the matching names, sorted. */
#define WILDCARD_POOL 4096 /* bytes of names the matches of one line take */

struct matches {
    char *pool;
    size_t used;
    char *names[SHELL_ARGS_MAX + 1];
    size_t count;
    const char *prefix; /* the typed directory part, kept in front */
    size_t prefix_length;
    const char *pattern;
    bool overflow;
};

static void add_match(void *context, const char *name, bool directory, uint64_t size)
{
    (void)directory;
    (void)size;
    struct matches *m = context;
    if ((name[0] == '.' && m->pattern[0] != '.') || !glob_match(m->pattern, name)) {
        return; /* hidden files only for a pattern that starts with '.' */
    }
    const size_t length = strlen(name);
    if (m->count == SHELL_ARGS_MAX + 1 || m->used + m->prefix_length + length + 1 > WILDCARD_POOL) {
        m->overflow = true;
        return;
    }
    char *at = m->pool + m->used;
    memcpy(at, m->prefix, m->prefix_length);
    memcpy(at + m->prefix_length, name, length + 1);
    m->used += m->prefix_length + length + 1;
    m->names[m->count++] = at;
}

/*
 * Replace each unquoted argument with wildcards in its last part by the
 * names that match (one that matches nothing stays as typed). *pool is
 * kmalloc()ed when first needed. False, after a message, if there are too
 * many.
 */
static bool expand_wildcards(size_t *argc, char **argv, bool *quoted, size_t max, char **pool)
{
    struct matches m = {0};
    for (size_t i = 1; i < *argc; i++) {
        if (quoted[i] || !glob_has_wildcards(argv[i])) {
            continue;
        }
        const char *slash = NULL;
        for (const char *c = argv[i]; *c != '\0'; c++) {
            if (*c == '/') {
                slash = c;
            }
        }
        const size_t prefix_length = slash != NULL ? (size_t)(slash - argv[i]) + 1 : 0;
        char typed_dir[PATH_MAX_LENGTH + 1];
        char dir[PATH_MAX_LENGTH + 1];
        if (prefix_length > PATH_MAX_LENGTH ||
            glob_has_wildcards(argv[i] + prefix_length) == false) {
            continue;
        }
        memcpy(typed_dir, argv[i], prefix_length);
        typed_dir[prefix_length] = '\0';
        if (prefix_length == 0) {
            typed_dir[0] = '.';
            typed_dir[1] = '\0';
        }
        bool has_wild_dir = false;
        for (size_t k = 0; k < prefix_length; k++) {
            has_wild_dir |= argv[i][k] == '*' || argv[i][k] == '?' || argv[i][k] == '[';
        }
        if (has_wild_dir || !path_resolve(cwd, typed_dir, dir, sizeof dir)) {
            continue;
        }
        if (*pool == NULL && (*pool = kmalloc(WILDCARD_POOL)) == NULL) {
            console_write("error: out of memory for wildcards\n");
            return false;
        }
        const size_t used = m.used;
        m = (struct matches){.pool = *pool,
                             .used = used,
                             .prefix = argv[i],
                             .prefix_length = prefix_length,
                             .pattern = argv[i] + prefix_length};
        (void)vfs_list(dir, add_match, &m);
        if (m.overflow || *argc - 1 + m.count > max) {
            console_write("error: too many names match ");
            console_write(argv[i]);
            console_putc('\n');
            return false;
        }
        if (m.count == 0) {
            continue;
        }
        for (size_t a = 1; a < m.count; a++) { /* sort: few names */
            for (size_t b = a; b > 0 && strcmp(m.names[b - 1], m.names[b]) > 0; b--) {
                char *swap = m.names[b];
                m.names[b] = m.names[b - 1];
                m.names[b - 1] = swap;
            }
        }
        for (size_t k = *argc; k > i + 1; k--) {
            argv[k - 1 + m.count - 1] = argv[k - 1];
            quoted[k - 1 + m.count - 1] = quoted[k - 1];
        }
        for (size_t k = 0; k < m.count; k++) {
            argv[i + k] = m.names[k];
            quoted[i + k] = true; /* not again */
        }
        *argc += m.count - 1;
        i += m.count - 1;
    }
    return true;
}

/* find [dir] [-name pattern] [-type f|d]: everything under dir. */
struct found {
    char **names;
    bool *directories;
    size_t count, capacity;
};

static void add_found(void *context, const char *name, bool directory, uint64_t size)
{
    (void)size;
    struct found *f = context;
    if (f->count == f->capacity) {
        const size_t capacity = f->capacity == 0 ? 16 : f->capacity * 2;
        char **names = kmalloc(capacity * sizeof *names);
        bool *directories = kmalloc(capacity * sizeof *directories);
        if (names == NULL || directories == NULL) {
            kfree(names);
            kfree(directories);
            return;
        }
        for (size_t i = 0; i < f->count; i++) {
            names[i] = f->names[i];
            directories[i] = f->directories[i];
        }
        kfree(f->names);
        kfree(f->directories);
        f->names = names;
        f->directories = directories;
        f->capacity = capacity;
    }
    const size_t length = strlen(name);
    char *copy = kmalloc(length + 1);
    if (copy == NULL) {
        return;
    }
    memcpy(copy, name, length + 1);
    f->names[f->count] = copy;
    f->directories[f->count] = directory;
    f->count++;
}

static void find_in(const char *path, const char *shown, const char *pattern, char type,
                    unsigned int depth, unsigned long *matches)
{
    struct found f = {0};
    if (depth > 16 || vfs_list(path, add_found, &f) != VFS_OK) {
        return;
    }
    for (size_t i = 0; i < f.count; i++) {
        char inner[PATH_MAX_LENGTH + 1];
        char inner_shown[PATH_MAX_LENGTH + 1];
        const size_t shown_length = strlen(shown);
        const size_t name_length = strlen(f.names[i]);
        const bool joined = path_resolve(path, f.names[i], inner, sizeof inner) &&
                            shown_length + 1 + name_length < sizeof inner_shown;
        if (joined) {
            memcpy(inner_shown, shown, shown_length);
            size_t n = shown_length;
            if (n == 0 || inner_shown[n - 1] != '/') {
                inner_shown[n++] = '/';
            }
            memcpy(inner_shown + n, f.names[i], name_length + 1);
            const bool type_ok = type == 0 || (type == 'd') == f.directories[i];
            if (type_ok && (pattern == NULL || glob_match(pattern, f.names[i]))) {
                console_write(inner_shown);
                console_putc('\n');
                (*matches)++;
            }
            if (f.directories[i]) {
                find_in(inner, inner_shown, pattern, type, depth + 1, matches);
            }
        }
        kfree(f.names[i]);
    }
    kfree(f.names);
    kfree(f.directories);
}

static void command_find(size_t argc, char **argv)
{
    const char *start = ".";
    const char *pattern = NULL;
    char type = 0;
    for (size_t i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-name") == 0 && i + 1 < argc) {
            pattern = argv[++i];
        } else if (strcmp(argv[i], "-type") == 0 && i + 1 < argc &&
                   (strcmp(argv[i + 1], "f") == 0 || strcmp(argv[i + 1], "d") == 0)) {
            type = argv[++i][0];
        } else if (argv[i][0] != '-' && i == 1) {
            start = argv[i];
        } else {
            console_write("usage: find [dir] [-name pattern] [-type f|d]\n");
            return;
        }
    }
    char path[PATH_MAX_LENGTH + 1];
    struct vfs_stat stat;
    if (!resolve(argv[0], start, path)) {
        return;
    }
    const enum vfs_error error = vfs_stat(path, &stat);
    if (error != VFS_OK || !stat.directory) {
        fs_error(argv[0], start, error != VFS_OK ? error : VFS_NOT_DIRECTORY);
        return;
    }
    unsigned long matches = 0;
    find_in(path, start, pattern, type, 0, &matches);
    if (matches == 0) {
        console_write("find: nothing found\n");
    }
}

/* While a line runs, Ctrl+C is for stopping its program, not a key. */
void shell_execute(char *line)
{
    keyboard_catch_interrupt(true);
    execute(line);
    keyboard_catch_interrupt(false);
}

static void run_expanded(size_t argc, char **argv);

/* ---- Not in help ---------------------------------------------------------- */

/* "cis moll": the text half as large again, or back to normal. */
static void toggle_big_text(void)
{
    const bool big = fb_console_scale() == FB_CONSOLE_SCALE;
    if (!fb_console_set_scale(big ? FB_CONSOLE_SCALE + 1 : FB_CONSOLE_SCALE)) {
        console_write("cis moll: no room for bigger text\n");
        return;
    }
    console_write(big ? "cis moll: big text (type cis moll again for normal)\n"
                      : "cis moll: normal text\n");
}

/* "limoncho": a picture, until a key is pressed. 32x32, one letter a pixel. */
/* clang-format off */
static const char *const LIMONCHO[32] = {
    "................................",
    ".........kkkkkkkkkk.............",
    "........khhhhhhhhhhk............",
    ".......khhhhhhhhhhhhk...........",
    ".......khsssssssssshk...........",
    ".......ksswwsssswwssk...........",
    ".......ksswksssswkssk...........",
    ".......kSssssSSssssSk...........",
    ".......kSsrrrrrrrrsSk...........",
    ".......kSSsrrrrrrsSSk...........",
    "........kSSssssssSSk............",
    ".........kkSSSSSSkk.............",
    "......kkkkkkkkkkkkkkkk..........",
    ".....kttttttttttttttttk.........",
    "....kttttttttttttttttttk.GGGGGG.",
    "...kttttttttttttttttttkssgggggg.",
    "...kttttttttttttttttttkssGG.....",
    "...kttttttttttttttttttk..GG.....",
    "...kTTTTTTTTTTTTTTTTTTk.........",
    "...kTTTTTTTTTTTTTTTTTTk.........",
    "....kTTTTTTTTTTTTTTTTk..........",
    ".....kppppppppppppppk...........",
    ".....kppppppkkppppppk...........",
    ".....kpppppk..kpppppk...........",
    ".....kpppppk..kpppppk...........",
    "....kbbbbbbk..kbbbbbbk..........",
    "....kkkkkkkk..kkkkkkkk..........",
    "................................",
    "................................",
    "................................",
    "................................",
    "................................",
};
/* clang-format on */

static uint32_t limoncho_color(char c)
{
    switch (c) {
    case 'k':
        return framebuffer_color(0x10, 0x10, 0x14); /* outline */
    case 'h':
        return framebuffer_color(0x3b, 0x2a, 0x1a); /* hair */
    case 's':
        return framebuffer_color(0xf1, 0xc2, 0x7d); /* skin */
    case 'S':
        return framebuffer_color(0xd9, 0xa0, 0x66);
    case 'w':
        return framebuffer_color(0xff, 0xff, 0xff); /* eyes */
    case 'r':
        return framebuffer_color(0xc0, 0x39, 0x2b); /* smile */
    case 't':
        return framebuffer_color(0xf5, 0xd3, 0x3a); /* a lemon-yellow shirt */
    case 'T':
        return framebuffer_color(0xd4, 0xb0, 0x20);
    case 'p':
        return framebuffer_color(0x2f, 0x4f, 0x8f); /* trousers */
    case 'b':
        return framebuffer_color(0x22, 0x22, 0x22); /* shoes */
    case 'g':
        return framebuffer_color(0x5a, 0x60, 0x6c); /* the pistol */
    case 'G':
        return framebuffer_color(0x2a, 0x2d, 0x33);
    default:
        return framebuffer_color(0x14, 0x18, 0x22); /* the console's background */
    }
}

/* Text in the console's font, each font pixel `scale` pixels square. */
static void limoncho_text(uint32_t x, uint32_t y, const char *text, uint32_t scale, uint32_t color)
{
    for (; *text != '\0'; text++, x += (FONT_GLYPH_WIDTH + 1) * scale) {
        for (unsigned int row = 0; row < FONT_GLYPH_HEIGHT; row++) {
            const uint8_t bits = font_glyph_row(*text, row);
            for (unsigned int column = 0; column < FONT_GLYPH_WIDTH; column++) {
                if (bits & (1u << (FONT_GLYPH_WIDTH - 1 - column))) {
                    framebuffer_fill_rect(x + column * scale, y + row * scale, scale, scale, color);
                }
            }
        }
    }
}

static bool serial_key(char *key);

/* A key typed now, or within `ticks` (then left for the next call). */
static bool key_within(uint64_t ticks)
{
    wait_prepare(&input_wait);
    char c;
    const bool typed = serial_key(&c) || keyboard_read_char(&c);
    if (!typed) {
        wait_sleep(ticks);
    }
    wait_finish(&input_wait);
    return typed;
}

/* The pistol in the picture: its barrel is rows 14 and 15, its muzzle
 * just right of column 30. */
#define LIMONCHO_MUZZLE_COLUMN 31
#define LIMONCHO_BARREL_ROW    14
#define LIMONCHO_SHOTS         8
#define LIMONCHO_SHOT_FRAMES   10 /* frames between two shots */
#define LIMONCHO_FLASH_FRAMES  4

/* A shot on the PC speaker: about 70 ms of tones changed at random every
 * fraction of a millisecond, lower and lower, which the ear takes for a
 * bang. The shell waits meanwhile. */
static void limoncho_bang_sound(uint32_t *seed)
{
    const uint64_t tick_ns = pit_tick_length_ns();
    uint64_t length = tick_ns == 0 ? 0 : 70000000u / tick_ns;
    length = length < 2 ? 2 : length;
    const uint64_t start = pit_ticks();
    for (uint64_t elapsed; (elapsed = pit_ticks() - start) < length;) {
        *seed = *seed * 1103515245u + 12345u;
        const uint32_t top = (uint32_t)(1800 - 1600 * elapsed / length); /* Hz */
        pit_speaker_tone(60 + (*seed >> 16) % top);
        for (int i = 0; i < 150; i++) {
            io_wait(); /* a microsecond or so each */
        }
    }
    pit_speaker_off();
}

/* Limoncho fires: a flash at the muzzle and BANG! above it, and the
 * bullets fly to the screen's right edge. The shots fired; fewer if a key
 * stopped it (*stopped). */
static uint32_t limoncho_shoots(const struct framebuffer_info *fb, uint32_t left, uint32_t top,
                                uint32_t pixel, bool *stopped)
{
    const uint32_t background = limoncho_color('.');
    const uint32_t muzzle_x = left + LIMONCHO_MUZZLE_COLUMN * pixel;
    const uint32_t barrel_y = top + LIMONCHO_BARREL_ROW * pixel;
    const uint32_t bang_x = left + 25 * pixel, bang_y = top + 9 * pixel + pixel / 2, bang_scale = 3;
    const uint32_t bang_w = 5 * (FONT_GLYPH_WIDTH + 1) * bang_scale;
    const uint32_t bang_h = FONT_GLYPH_HEIGHT * bang_scale;
    const uint32_t bullet_w = 2 * pixel, bullet_h = pixel * 2 / 3;
    const uint32_t bullet_y = barrel_y + pixel - bullet_h / 2;
    uint64_t frame_ticks = 30000000u / pit_tick_length_ns(); /* 30 ms */
    frame_ticks = frame_ticks == 0 ? 1 : frame_ticks;

    uint32_t bullets[LIMONCHO_SHOTS] = {0}; /* their left edges; 0: gone */
    uint32_t fired = 0, flash = 0, seed = (uint32_t)pit_ticks();
    *stopped = false;
    for (uint32_t frame = 0;; frame++) {
        bool flying = false;
        for (uint32_t i = 0; i < fired; i++) {
            if (bullets[i] == 0) {
                continue;
            }
            framebuffer_fill_rect(bullets[i], bullet_y, bullet_w, bullet_h, background);
            bullets[i] += 2 * pixel;
            if (bullets[i] + bullet_w > fb->width) {
                bullets[i] = 0;
                continue;
            }
            framebuffer_fill_rect(bullets[i], bullet_y, bullet_w, bullet_h,
                                  framebuffer_color(0xff, 0xe0, 0x70));
            flying = true;
        }
        if (fired < LIMONCHO_SHOTS && frame % LIMONCHO_SHOT_FRAMES == 0) {
            /* An orange star around a yellow core, two pixels square. */
            const uint32_t orange = framebuffer_color(0xff, 0x8c, 0x1a);
            framebuffer_fill_rect(muzzle_x, barrel_y - pixel, 2 * pixel, 4 * pixel, orange);
            framebuffer_fill_rect(muzzle_x + 2 * pixel, barrel_y, pixel, 2 * pixel, orange);
            framebuffer_fill_rect(muzzle_x, barrel_y, 2 * pixel, 2 * pixel,
                                  framebuffer_color(0xff, 0xf4, 0xa0));
            limoncho_text(bang_x, bang_y, "BANG!", bang_scale, framebuffer_color(0xe7, 0x4c, 0x3c));
            bullets[fired++] = muzzle_x + 3 * pixel;
            flash = LIMONCHO_FLASH_FRAMES;
            flying = true;
            limoncho_bang_sound(&seed);
        } else if (flash > 0 && --flash == 0) {
            framebuffer_fill_rect(muzzle_x, barrel_y - pixel, 3 * pixel, 4 * pixel, background);
            framebuffer_fill_rect(bang_x, bang_y, bang_w, bang_h, background);
        }
        if (fired == LIMONCHO_SHOTS && !flying && flash == 0) {
            return fired;
        }
        if (key_within(frame_ticks)) {
            *stopped = true;
            return fired;
        }
    }
}

static void show_limoncho(void)
{
    const struct framebuffer_info *fb = framebuffer_get();
    if (fb == NULL || !fb_console_ready() || fb->width < 420 || fb->height < 520) {
        console_write("limoncho: the screen is too small\n");
        return;
    }
    fb_console_set_hidden(true); /* the console keeps its text meanwhile */
    framebuffer_fill_rect(0, 0, fb->width, fb->height, limoncho_color('.'));
    const uint32_t pixel = 12;
    const uint32_t left = (fb->width - 32 * pixel) / 2;
    const uint32_t top = (fb->height - 32 * pixel - 90) / 2;
    for (uint32_t y = 0; y < 32; y++) {
        for (uint32_t x = 0; x < 32; x++) {
            framebuffer_fill_rect(left + x * pixel, top + y * pixel, pixel, pixel,
                                  limoncho_color(LIMONCHO[y][x]));
        }
    }
    const char *name = "LIMONCHO";
    const uint32_t name_x = (fb->width - 8 * (FONT_GLYPH_WIDTH + 1) * 6) / 2;
    limoncho_text(name_x, top + 32 * pixel - 40, name, 6, framebuffer_color(0xf5, 0xd3, 0x3a));
    bool stopped;
    const uint32_t shots = limoncho_shoots(fb, left, top, pixel, &stopped);
    if (!stopped) {
        const char *hint = "press any key";
        limoncho_text((fb->width - 13 * (FONT_GLYPH_WIDTH + 1) * 2) / 2, top + 32 * pixel + 40,
                      hint, 2, framebuffer_color(0x80, 0x88, 0x98));
        (void)wait_for_char(); /* a key that stopped it was taken already */
    }
    fb_console_set_hidden(false);
    console_write("limoncho: ");
    write_dec(shots);
    console_write(shots == 1 ? " shot" : " shots");
    console_write(stopped ? ", stopped by a key\n" : " fired\n");
}

/* Lines that run something not in help, or false. */
static bool run_secret(size_t argc, char **argv)
{
    if (argc == 2 && strcmp(argv[0], "cis") == 0 && strcmp(argv[1], "moll") == 0) {
        toggle_big_text();
        return true;
    }
    if (argc == 1 && strcmp(argv[0], "limoncho") == 0) {
        show_limoncho();
        return true;
    }
    return false;
}

static void execute(char *typed)
{
    /* Room for one argument more: a pipe's input file. */
    char *argv[SHELL_ARGS_MAX + 2];
    size_t argc;

    char aliased[EXPANDED_LINE_MAX + 1];
    char line[EXPANDED_LINE_MAX + 1];
    if (!apply_alias(typed, aliased, sizeof aliased)) {
        console_write("error: the line is too long with its alias\n");
        return;
    }
    const enum expand_result expanded =
        expand_variables(aliased, line, sizeof line, lookup_variable, NULL);
    if (expanded != EXPAND_OK) {
        console_write(expanded == EXPAND_TOO_LONG
                          ? "error: the line is too long with its variables\n"
                          : "error: ${ needs a name and }\n");
        return;
    }
    bool quoted[SHELL_ARGS_MAX + 2];
    const enum args_result result =
        args_split_quoted(line, argv, quoted, SHELL_ARGS_MAX + 1, &argc);
    if (result != ARGS_OK) {
        console_write("error: ");
        console_write(args_result_name(result));
        console_putc('\n');
        return;
    }
    if (run_secret(argc, argv)) {
        return;
    }
    /* calc's '*' multiplies. */
    char *pool = NULL;
    if (argc > 0 && strcmp(argv[0], "calc") != 0 &&
        !expand_wildcards(&argc, argv, quoted, SHELL_ARGS_MAX + 1, &pool)) {
        kfree(pool);
        return;
    }
    run_expanded(argc, argv);
    kfree(pool);
}

/* The line split, its variables and wildcards expanded. */
static void run_expanded(size_t argc, char **argv)
{
    /* A last argument "&" runs the command in the background. */
    const bool background = argc > 0 && strcmp(argv[argc - 1], "&") == 0;
    if (background) {
        argc--;
    }
    const char *redirect;
    bool append = false;
    if (argc == 0 || !take_redirection(&argc, argv, &redirect, &append)) {
        return;
    }
    bool piped = false;
    for (size_t i = 0; i < argc; i++) {
        if (strcmp(argv[i], "|") == 0) {
            piped = true;
            if (i == 0 || i + 1 == argc || strcmp(argv[i + 1], "|") == 0) {
                console_write("error: | needs a command on each side\n");
                return;
            }
        }
    }
    if (redirect == NULL && !piped) {
        run_line(argc, argv, background);
        return;
    }
    if (background) {
        console_write("error: a background command cannot write to a file or a pipe\n");
        return;
    }
    run_pipeline(argc, argv, redirect, append);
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
    const char *abbreviation;
    if (read_local_time(&date, &abbreviation)) {
        char text[RTC_DATE_TEXT_SIZE];
        rtc_format(&date, text);
        fb_console_set_title(NULL, text);
    }
}

/* Keys typed in a terminal on the serial port (see lib/term_input.h). */
static struct term_input serial_input;
static uint64_t serial_last_byte;

static bool serial_key(char *key)
{
    if (term_input_take(&serial_input, key)) {
        return true;
    }
    char byte;
    while (uart16550_read(&byte)) {
        serial_last_byte = pit_ticks();
        if (term_input_feed(&serial_input, (uint8_t)byte, key)) {
            return true;
        }
    }
    /* An ESC with nothing after it for a tick or two is the Esc key. */
    return pit_ticks() > serial_last_byte + 2 && term_input_idle(&serial_input, key);
}

static uint64_t idle_ticks_for_input(void);

static bool desktop_poll_key(char *key)
{
    update_clock();
    if (serial_key(key)) {
        return true;
    }
    return keyboard_read_char(key);
}

static void desktop_clock(char *text, size_t size)
{
    struct rtc_date date;
    const char *abbreviation;
    text[0] = '\0';
    if (size >= RTC_DATE_TEXT_SIZE && read_local_time(&date, &abbreviation)) {
        rtc_format(&date, text);
    }
}

static void desktop_run_command(const char *command)
{
    char line[LINE_EDITOR_MAX + 1];
    size_t n = 0;
    for (; command[n] != '\0' && n < LINE_EDITOR_MAX; n++) {
        line[n] = command[n];
    }
    line[n] = '\0';
    execute(line);
}

/* desktop: the graphical desktop (kernel/desktop.c). */
static void command_desktop(size_t argc, char **argv)
{
    (void)argc;
    static const struct desktop_host host = {desktop_poll_key, desktop_clock, desktop_run_command,
                                             idle_ticks_for_input};
    if (!desktop_run(&host)) {
        console_write(argv[0]);
        console_write(": needs the framebuffer and 8 MiB of memory\n");
    }
}

/* At the prompt, the mouse wheel scrolls the screen. */
static bool wheel_scrolls;
#define WHEEL_LINES 3 /* a notch */

/* How long to sleep with nothing typed: until the clock's next second, or
 * a tick if a byte came on the serial port just now (an Esc alone is told
 * from the start of an escape sequence by the pause after it). */
static uint64_t idle_ticks_for_input(void)
{
    const uint64_t now = pit_ticks();
    if (now <= serial_last_byte + 3) {
        return 1;
    }
    const uint64_t per_second = 1000000000u / pit_tick_length_ns();
    return per_second - now % per_second;
}

static char wait_for_char(void)
{
    for (;;) {
        update_clock();
        /* Listed first, then every source checked: a key, a byte or a
         * wheel turn after the checks wakes it (kernel/waitq.h). Asleep,
         * the shell leaves CPU 0 to other threads. */
        wait_prepare(&input_wait);
        if (wheel_scrolls) {
            const int32_t notches = mouse_take_wheel();
            if (notches != 0) {
                console_scroll_view(-notches * WHEEL_LINES);
                continue;
            }
        }
        char c;
        if (serial_key(&c) || keyboard_read_char(&c)) {
            wait_finish(&input_wait);
            return c;
        }
        wait_sleep(idle_ticks_for_input());
    }
}

/* The line editor's output goes to the console. */
static void editor_putc(void *context, char c)
{
    (void)context;
    console_putc(c);
}

/* Tab on a word after the first: the names in the directory it names so
 * far, as it would be typed ("/tmp/fr" lists /tmp: "/tmp/fruit", ...). */
#define COMPLETION_POOL 4096

struct completion {
    char *pool;
    size_t used;
    const char **candidates;
    size_t count, max;
    const char *typed_dir; /* the word up to its last '/', with it */
    size_t typed_length;
    const char *part; /* after it */
};

static void add_completion(void *context, const char *name, bool directory, uint64_t size)
{
    (void)size;
    struct completion *c = context;
    const size_t part_length = strlen(c->part);
    const size_t name_length = strlen(name);
    if (c->count == c->max || name_length < part_length ||
        memcmp(name, c->part, part_length) != 0 || (name[0] == '.' && c->part[0] != '.')) {
        return;
    }
    const size_t need = c->typed_length + name_length + (directory ? 2 : 1);
    if (c->used + need > COMPLETION_POOL) {
        return;
    }
    char *at = c->pool + c->used;
    memcpy(at, c->typed_dir, c->typed_length);
    memcpy(at + c->typed_length, name, name_length);
    size_t n = c->typed_length + name_length;
    if (directory) {
        at[n++] = '/';
    }
    at[n] = '\0';
    c->used += n + 1;
    c->candidates[c->count++] = at;
}

static size_t complete_path(void *context, const char *word, const char **candidates, size_t max)
{
    (void)context;
    static char pool[COMPLETION_POOL];
    size_t slash = 0;
    bool has_slash = false;
    for (size_t i = 0; word[i] != '\0'; i++) {
        if (word[i] == '/') {
            slash = i;
            has_slash = true;
        }
    }
    const size_t typed_length = has_slash ? slash + 1 : 0;
    char dir_typed[PATH_MAX_LENGTH + 1];
    char dir[PATH_MAX_LENGTH + 1];
    if (typed_length > PATH_MAX_LENGTH) {
        return 0;
    }
    memcpy(dir_typed, word, typed_length);
    dir_typed[typed_length] = '\0';
    if (!path_resolve(cwd, typed_length == 0 ? "." : dir_typed, dir, sizeof dir)) {
        return 0;
    }
    struct completion c = {.pool = pool,
                           .candidates = candidates,
                           .max = max,
                           .typed_dir = word,
                           .typed_length = typed_length,
                           .part = word + typed_length};
    (void)vfs_list(dir, add_completion, &c);
    return c.count;
}

/* The command names, for Tab completion. */
static const char *command_names[COMMAND_COUNT];

/* Draw the prompt in its color; also the editor's redraws of it. */
static void color_prompt(void *context, bool prompt)
{
    (void)context;
    console_set_prompt(prompt);
}

/* An empty history, and the editor ready for lines. */
static void start_editor(void)
{
    line_editor_init(&editor, editor_putc, NULL);
    line_editor_set_words(&editor, command_names, COMMAND_COUNT);
    line_editor_set_completer(&editor, complete_path);
    line_editor_set_prompt_hook(&editor, color_prompt);
}

/* "aureon> " for root, "alice@aureon> " for others. */
static char shell_prompt[ACCOUNT_NAME_MAX + sizeof "@" PROMPT] = PROMPT;

/* The next user gets nothing of the last one's: an alias left behind would
 * run as them, and the history, the variables and the screen may hold
 * secrets. */
static void change_user(void)
{
    char name[ACCOUNT_NAME_MAX + 1];
    memcpy(name, login_name, sizeof name);
    login_wanted = false;
    memset(variables, 0, sizeof variables);
    memset(aliases, 0, sizeof aliases);
    set_last_status(0);
    memset(&editor, 0, sizeof editor);
    start_editor();
    console_clear();
    users_login(name[0] != '\0' ? name : NULL, wait_for_char);

    memcpy(shell_prompt, PROMPT, sizeof PROMPT);
    cwd[0] = '/';
    cwd[1] = '\0';
    if (sched_current_uid() == 0) {
        return;
    }
    users_name(sched_current_uid(), name);
    const size_t length = strlen(name);
    memcpy(shell_prompt, name, length);
    memcpy(shell_prompt + length, "@" PROMPT, sizeof "@" PROMPT);
    char home[USERS_HOME_SIZE];
    users_home(home);
    memcpy(variables[0].name, "HOME", 5);
    memcpy(variables[0].value, home, strlen(home) + 1);
    if (vfs_access(home, VFS_SEARCH) == VFS_OK) {
        memcpy(cwd, home, strlen(home) + 1);
    }
}

void shell_run(void)
{
    char line[LINE_EDITOR_MAX + 1];

    load_timezone();
    users_load();
    for (size_t i = 0; i < COMMAND_COUNT; i++) {
        command_names[i] = commands[i].name;
    }
    start_editor();
    (void)mouse_init(); /* for the wheel; no mouse, no wheel */
    console_write("[shell] " AUREON_NAME " shell; type 'help' for commands\n");
    if (users_exist()) {
        change_user();
    }
    console_write("\n  \x1b[96m*\x1b[94m*\x1b[95m*" COLOR_RESET "  Welcome to \x1b[97m" AUREON_NAME
                  " " AUREON_VERSION_STRING COLOR_RESET "  \x1b[95m*\x1b[94m*\x1b[96m*" COLOR_RESET
                  "\n  " COLOR_NAME "help" COLOR_RESET " lists the commands, " COLOR_NAME
                  "ls /bin" COLOR_RESET " the programs; games: " COLOR_PROGRAM
                  "starfall worm life" COLOR_RESET "\n  " COLOR_NAME "desktop" COLOR_RESET
                  " opens the graphical desktop, with icons for everything\n\n");
    for (;;) {
        console_reset_color();
        console_set_prompt(true);
        console_write(shell_prompt);
        console_set_prompt(false);
        line_editor_start(&editor, shell_prompt);
        enum line_editor_result result;
        wheel_scrolls = true;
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
        wheel_scrolls = false;
        if (result == LINE_EDITOR_DONE) {
            /* shell_execute() splits the line in place: give it a copy. */
            const char *typed = line_editor_line(&editor);
            size_t i = 0;
            for (; typed[i] != '\0'; i++) {
                line[i] = typed[i];
            }
            line[i] = '\0';
            shell_execute(line);
            if (login_wanted) {
                change_user();
            }
        }
    }
}
