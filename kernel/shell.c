/*
 * kernel/shell.c - A minimal interactive shell. See shell.h.
 */
#include "kernel/shell.h"

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/cpuid.h"
#include "arch/x86_64/cpuid_decode.h"
#include "arch/x86_64/irq.h"
#include "drivers/input/keyboard.h"
#include "drivers/net/e1000.h"
#include "drivers/pci/pci.h"
#include "drivers/rtc/rtc.h"
#include "drivers/serial/uart16550.h"
#include "drivers/storage/ahci.h"
#include "drivers/timer/pit.h"
#include "drivers/video/fb_console.h"
#include "drivers/video/framebuffer.h"
#include "kernel/console.h"
#include "kernel/edit.h"
#include "kernel/net.h"
#include "kernel/power.h"
#include "kernel/process.h"
#include "kernel/programs.h"
#include "kernel/sched.h"
#include "kernel/tcp.h"
#include "kernel/version.h"
#include "kernel/vfs.h"
#include "lib/args.h"
#include "lib/crc32.h"
#include "lib/dns.h"
#include "lib/format.h"
#include "lib/http.h"
#include "lib/key_codes.h"
#include "lib/line_editor.h"
#include "lib/path.h"
#include "lib/ramfs.h"
#include "lib/string.h"
#include "lib/term_input.h"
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

/* The shell's current directory: a canonical path (see lib/path.h). */
static char cwd[PATH_MAX_LENGTH + 1] = "/";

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
    if (error == VFS_OK && !st.directory) {
        error = VFS_NOT_DIRECTORY;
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
static void list_entry(void *context, const char *name, bool directory, uint64_t size)
{
    (void)context;
    console_write(name);
    size_t width = strlen(name);
    if (directory) {
        console_write("/\n");
        return;
    }
    do {
        console_putc(' ');
        width++;
    } while (width < RAMFS_NAME_MAX + 2);
    write_dec(size);
    console_write(size == 1 ? " byte\n" : " bytes\n");
}

static void command_ls(size_t argc, char **argv)
{
    char path[PATH_MAX_LENGTH + 1];
    const char *typed = argc > 1 ? argv[1] : ".";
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
        list_entry(NULL, name, false, st.size);
        return;
    }
    if (error == VFS_OK) {
        error = vfs_list(path, list_entry, NULL);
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

static enum vfs_error cat(const char *path)
{
    void *data;
    size_t size;
    const enum vfs_error error = vfs_read_all(path, &data, &size);
    if (error != VFS_OK) {
        return error;
    }
    const char *text = data;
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

static void command_cp(size_t argc, char **argv)
{
    char from[PATH_MAX_LENGTH + 1], to[PATH_MAX_LENGTH + 1];
    if (!need_args(argc, 2, argv[0], "from to") || !resolve(argv[0], argv[1], from) ||
        !resolve(argv[0], argv[2], to)) {
        return;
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
            console_write("cp: path too long\n");
            return;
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
        return;
    }
    error = vfs_write(to, data, size, false);
    kfree(data);
    if (error != VFS_OK) {
        fs_error(argv[0], argv[2], error);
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
    const enum vfs_error error = vfs_mount_disk();
    if (error == VFS_NO_DISK) {
        console_write(argv[0]);
        console_write(": no disk\n");
    }
}

static void command_format(size_t argc, char **argv)
{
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
    }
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
        console_write(VFS_DISK_PATH "  FAT32 \"");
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

static const char *state_name(const struct sched_info *info)
{
    if (info->current) {
        return "running";
    }
    return info->state == SCHED_SLEEPING ? "sleeping" : "ready";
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
    }
}

static void write_ip(net_ip ip)
{
    char text[NET_IP_TEXT_SIZE];
    net_format_ip(ip, text);
    console_write(text);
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
    console_write(e1000_link_up() ? ", link up\n" : ", link down\n");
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
    uint64_t sent, received, errors;
    e1000_counters(&sent, &received, &errors);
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
    struct ahci_disk_info info;
    if (!ahci_disk(&info)) {
        console_write("no disk\n");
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
    {"date", "", "the date and time from the CMOS clock", 0, command_date, false},
    {"history", "", "the lines typed so far", 0, command_history, false},
    {"ls", "[path]", "list a directory", 1, command_ls, false},
    {"cd", "[path]", "change directory (to / without one)", 1, command_cd, false},
    {"pwd", "", "print the current directory", 0, command_pwd, false},
    {"mkdir", "dir ...", "make directories", SHELL_ARGS_MAX, command_mkdir, false},
    {"touch", "file ...", "make empty files", SHELL_ARGS_MAX, command_touch, false},
    {"cat", "file ...", "print files", SHELL_ARGS_MAX, command_cat, false},
    {"write", "file text", "replace a file's text", SHELL_ARGS_MAX, command_write, false},
    {"append", "file text", "add a line to a file", SHELL_ARGS_MAX, command_append, false},
    {"cp", "from to", "copy a file", 2, command_cp, false},
    {"edit", "file", "edit a file on the full screen", 1, command_edit, false},
    {"rm", "path ...", "remove files and empty directories", SHELL_ARGS_MAX, command_rm, false},
    {"ps", "", "list the threads", 0, command_ps, false},
    {"kill", "id", "end a thread", 1, command_kill, false},
    {"sleep", "seconds", "wait (with & : in the background)", 1, command_sleep, true},
    {"primes", "limit", "count primes, to keep the CPU busy", 1, command_primes, true},
    {"disk", "", "the SATA disk, if there is one", 0, command_disk, false},
    {"mount", "", "mount the disk's FAT32 at /disk", 0, command_mount, false},
    {"format", "disk [label]", "erase the disk: new FAT32", 2, command_format, false},
    {"df", "", "space used and free", 0, command_df, false},
    {"ifconfig", "", "the network card and addresses", 0, command_ifconfig, false},
    {"ping", "host [count]", "send ICMP echo requests", 2, command_ping, false},
    {"host", "name [server]", "look a name up in DNS", 2, command_host, false},
    {"wget", "url [file]", "download a file over HTTP", 2, command_wget, false},
    {"crc32", "file ...", "CRC-32 and size of files", SHELL_ARGS_MAX, command_crc32, false},
    {"clear", "", "clear the screen", 0, command_clear, false},
    {"about", "", "about this system", 0, command_about, false},
    {"reboot", "", "restart the computer", 0, command_reboot, false},
    {"shutdown", "", "power the computer off", 0, command_shutdown, false},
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
    const uint32_t id = sched_spawn(command->name, run_job, job);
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
    const uint32_t id = process_spawn(name, data, size, argc, argv, &error);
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
    sched_wait(id);
    return true;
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
    /* A last argument "&" runs the command in the background. */
    const bool background = argc > 0 && strcmp(argv[argc - 1], "&") == 0;
    if (background) {
        argc--;
    }
    if (argc == 0) {
        return;
    }
    const struct command *command = find_command(argv[0]);
    if (command == NULL && run_program(argc, argv, background)) {
        return;
    }
    if (command == NULL) {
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

static char wait_for_char(void)
{
    for (;;) {
        update_clock();
        char c;
        if (serial_key(&c)) {
            return c;
        }
        /* Check with interrupts off, so a key cannot arrive between the
         * check and the HLT and be left waiting. */
        cpu_disable_interrupts();
        if (keyboard_read_char(&c)) {
            cpu_enable_interrupts();
            return c;
        }
        if (sched_others_ready()) {
            /* Background threads run while nothing is typed. */
            cpu_enable_interrupts();
            sched_yield();
            continue;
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
