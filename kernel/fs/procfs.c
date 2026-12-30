/*
 * kernel/fs/procfs.c - /proc. See procfs.h.
 */
#include "kernel/fs/procfs.h"

#include "arch/x86_64/cpuid.h"
#include "arch/x86_64/cpuid_decode.h"
#include "arch/x86_64/smp.h"
#include "drivers/timer/pit.h"
#include "kernel/net/net.h"
#include "kernel/net/tcp.h"
#include "kernel/power/battery.h"
#include "kernel/sched/sched.h"
#include "kernel/ui/shell.h"
#include "kernel/version.h"
#include "lib/format.h"
#include "lib/net/net.h"
#include "lib/string.h"
#include "mm/kheap.h"
#include "mm/pmm.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A growing text. On running out of memory it stops growing, and
 * `failed` says so. */
struct text {
    char *data;
    size_t size, capacity;
    bool failed;
};

static void add(struct text *t, const char *s)
{
    for (; *s != '\0' && !t->failed; s++) {
        if (t->size == t->capacity) {
            const size_t capacity = t->capacity == 0 ? 512 : t->capacity * 2;
            char *bigger = kmalloc(capacity);
            if (bigger == NULL) {
                t->failed = true;
                return;
            }
            if (t->data != NULL) {
                memcpy(bigger, t->data, t->size);
                kfree(t->data);
            }
            t->data = bigger;
            t->capacity = capacity;
        }
        t->data[t->size++] = *s;
    }
}

static void add_number(struct text *t, uint64_t value)
{
    char number[FORMAT_DEC_U64_BUFFER_SIZE];
    format_dec_u64(number, sizeof number, value);
    add(t, number);
}

/* "name:   value unit\n", the value right-aligned like Linux's meminfo. */
static void add_field(struct text *t, const char *name, uint64_t value, const char *unit)
{
    char number[FORMAT_DEC_U64_BUFFER_SIZE];
    const size_t digits = format_dec_u64(number, sizeof number, value);
    add(t, name);
    add(t, ":");
    for (size_t column = strlen(name) + 1; column + digits < 24; column++) {
        add(t, " ");
    }
    add(t, number);
    if (unit[0] != '\0') {
        add(t, " ");
        add(t, unit);
    }
    add(t, "\n");
}

static void version(struct text *t)
{
    add(t, AUREON_NAME " " AUREON_VERSION_STRING " (x86_64, built " __DATE__ ")\n");
}

static uint64_t milliseconds(void)
{
    return pit_ticks() * (pit_tick_length_ns() / 1000u) / 1000u;
}

/* Seconds since the timer started, with hundredths: "123.45". */
static void uptime(struct text *t)
{
    const uint64_t ms = milliseconds();
    add_number(t, ms / 1000);
    add(t, ".");
    const uint64_t hundredths = ms % 1000 / 10;
    if (hundredths < 10) {
        add(t, "0");
    }
    add_number(t, hundredths);
    add(t, "\n");
}

/* "2026-12-30 20:15:00 EET": the local time. */
static void date(struct text *t)
{
    struct rtc_date now;
    const char *zone;
    char text[RTC_DATE_TEXT_SIZE];
    if (!shell_local_time(&now, &zone)) {
        add(t, "unknown\n");
        return;
    }
    rtc_format(&now, text);
    add(t, text);
    add(t, " ");
    add(t, zone);
    add(t, "\n");
}

static void meminfo(struct text *t)
{
    const uint64_t page_kb = 4;
    const struct kheap_stats heap = kheap_stats();
    add_field(t, "MemTotal", pmm_tracked_page_count() * page_kb, "kB");
    add_field(t, "MemFree", pmm_free_page_count() * page_kb, "kB");
    add_field(t, "HeapSize", heap.chunk_bytes / 1024, "kB");
    add_field(t, "HeapUsed", heap.used_bytes / 1024, "kB");
    add_field(t, "HeapAllocations", heap.allocation_count, "");
}

static void cpuinfo(struct text *t)
{
    const struct cpuid_result leaf0 = cpuid(0);
    char vendor[CPUID_VENDOR_SIZE];
    cpuid_vendor(leaf0.ebx, leaf0.edx, leaf0.ecx, vendor);
    add(t, "vendor:    ");
    add(t, vendor);
    add(t, "\n");
    if (cpuid(0x80000000u).eax >= 0x80000004u) {
        uint32_t registers[12];
        for (uint32_t i = 0; i < 3; i++) {
            const struct cpuid_result r = cpuid(0x80000002u + i);
            registers[4 * i] = r.eax;
            registers[4 * i + 1] = r.ebx;
            registers[4 * i + 2] = r.ecx;
            registers[4 * i + 3] = r.edx;
        }
        char brand[CPUID_BRAND_SIZE];
        cpuid_brand(registers, brand);
        add(t, "model:     ");
        add(t, brand);
        add(t, "\n");
    }
    if (leaf0.eax >= 1) {
        const struct cpuid_result leaf1 = cpuid(1);
        const struct cpuid_signature s = cpuid_decode_signature(leaf1.eax);
        add(t, "family:    ");
        add_number(t, s.family);
        add(t, "\nmodel id:  ");
        add_number(t, s.model);
        add(t, "\nstepping:  ");
        add_number(t, s.stepping);
        char features[160];
        cpuid_features(leaf1.edx, leaf1.ecx, features, sizeof features);
        add(t, "\nfeatures:  ");
        add(t, features);
        add(t, "\n");
    }
    /* Per CPU running threads: what ran there. */
    for (unsigned int i = 0; i < SMP_CPU_MAX; i++) {
        struct sched_cpu_stats s;
        if (!sched_cpu_stats(i, &s)) {
            continue;
        }
        add(t, "cpu ");
        add_number(t, i);
        add(t, ":     ");
        add_number(t, s.switches_in);
        add(t, " thread switches, ");
        add_number(t, smp_cpus[i].user_calls);
        add(t, " system calls from programs\n");
    }
}

/* The scheduler per CPU, and its lock. */
static void sched(struct text *t)
{
    add(t, "cpu switches busy-ticks idle-ticks steals queued lock-taken lock-waited "
           "latency-avg-us latency-max-us timed-wakeups\n");
    for (unsigned int i = 0; i < SMP_CPU_MAX; i++) {
        struct sched_cpu_stats s;
        if (!sched_cpu_stats(i, &s)) {
            continue;
        }
        add_number(t, i);
        add(t, " ");
        add_number(t, s.switches_in);
        add(t, " ");
        add_number(t, s.busy_ticks);
        add(t, " ");
        add_number(t, s.idle_ticks);
        add(t, " ");
        add_number(t, s.steals);
        add(t, " ");
        add_number(t, s.queued);
        add(t, " ");
        add_number(t, s.lock_taken);
        add(t, " ");
        add_number(t, s.lock_waited);
        add(t, " ");
        add_number(t, s.latency_count != 0 ? s.latency_total_us / s.latency_count : 0);
        add(t, " ");
        add_number(t, s.latency_max_us);
        add(t, " ");
        add_number(t, s.timed_wakeups);
        add(t, "\n");
    }
    uint64_t acquired, contended;
    sched_lock_stats(&acquired, &contended);
    add(t, "table lock taken ");
    add_number(t, acquired);
    add(t, ", waited ");
    add_number(t, contended);
    add(t, "\n");
}

static void threads(struct text *t)
{
    struct sched_info info[SCHED_MAX_THREADS];
    const size_t count = sched_list(info, SCHED_MAX_THREADS);
    add(t, "id state ticks name\n");
    for (size_t i = 0; i < count; i++) {
        add_number(t, info[i].id);
        add(t, info[i].current                   ? " running "
               : info[i].state == SCHED_SLEEPING ? " sleeping "
               : info[i].state == SCHED_BLOCKED  ? " blocked "
                                                 : " ready ");
        add_number(t, info[i].ticks);
        add(t, " ");
        add(t, info[i].name);
        add(t, "\n");
    }
}

static void net(struct text *t)
{
    uint8_t mac[6];
    struct net_config config;
    if (!net_info(mac, &config)) {
        add(t, "no network card\n");
        return;
    }
    char text[NET_MAC_TEXT_SIZE > NET_IP_TEXT_SIZE ? NET_MAC_TEXT_SIZE : NET_IP_TEXT_SIZE];
    net_format_mac(mac, text);
    add(t, "mac      ");
    add(t, text);
    const struct {
        const char *name;
        net_ip ip;
    } fields[] = {{"\naddress  ", config.address},
                  {"\nnetmask  ", config.netmask},
                  {"\ngateway  ", config.gateway},
                  {"\ndns      ", config.dns}};
    for (size_t i = 0; i < sizeof fields / sizeof fields[0]; i++) {
        net_format_ip(fields[i].ip, text);
        add(t, fields[i].name);
        add(t, text);
    }
    struct net_stats stats;
    net_get_stats(&stats);
    add(t, "\nframes   ");
    add_number(t, stats.frames_in + stats.frames_out);
    add(t, "\n");
}

/* "none", or the charge in percent and "charging", "plugged-in" or "in-use". */
static void battery(struct text *t)
{
    struct battery_state b;
    battery_read(&b);
    if (!b.present) {
        add(t, "none\n");
        return;
    }
    add_number(t, b.percent);
    add(t, b.charging ? " charging\n" : b.on_ac ? " plugged-in\n" : " in-use\n");
}

/* The ARP cache: address and MAC, one a line. */
static void arp(struct text *t)
{
    net_ip ips[16];
    uint8_t macs[16][6];
    const size_t count = net_arp_entries(ips, macs, 16);
    add(t, "address          mac\n");
    for (size_t i = 0; i < count && i < 16; i++) {
        char text[NET_MAC_TEXT_SIZE > NET_IP_TEXT_SIZE ? NET_MAC_TEXT_SIZE : NET_IP_TEXT_SIZE];
        net_format_ip(ips[i], text);
        add(t, text);
        for (size_t n = strlen(text); n < 17; n++) {
            add(t, " ");
        }
        net_format_mac(macs[i], text);
        add(t, text);
        add(t, "\n");
    }
}

/* The TCP connections: state, local port, remote address and port. */
static void tcp(struct text *t)
{
    struct tcp_info connections[16];
    const size_t count = tcp_list(connections, 16);
    add(t, "state         local  remote\n");
    for (size_t i = 0; i < count && i < 16; i++) {
        add(t, connections[i].state);
        for (size_t n = strlen(connections[i].state); n < 14; n++) {
            add(t, " ");
        }
        add_number(t, connections[i].local_port);
        add(t, connections[i].local_port < 10000 ? "   " : "  ");
        if (connections[i].remote != 0) {
            char text[NET_IP_TEXT_SIZE];
            net_format_ip(connections[i].remote, text);
            add(t, text);
            add(t, ":");
            add_number(t, connections[i].remote_port);
        } else {
            add(t, "*");
        }
        add(t, "\n");
    }
}

static const struct {
    const char *name;
    void (*write)(struct text *t);
} files[] = {
    {"version", version}, {"uptime", uptime}, {"meminfo", meminfo}, {"cpuinfo", cpuinfo},
    {"threads", threads}, {"net", net},       {"arp", arp},         {"tcp", tcp},
    {"sched", sched},     {"date", date},     {"battery", battery},
};

#define FILE_COUNT (sizeof files / sizeof files[0])

size_t procfs_count(void)
{
    return FILE_COUNT;
}

const char *procfs_name(size_t i)
{
    return i < FILE_COUNT ? files[i].name : NULL;
}

bool procfs_exists(const char *name)
{
    for (size_t i = 0; i < FILE_COUNT; i++) {
        if (strcmp(files[i].name, name) == 0) {
            return true;
        }
    }
    return false;
}

bool procfs_read(const char *name, char **data, size_t *size)
{
    for (size_t i = 0; i < FILE_COUNT; i++) {
        if (strcmp(files[i].name, name) == 0) {
            struct text t = {0};
            files[i].write(&t);
            if (t.failed) {
                kfree(t.data);
                return false;
            }
            *data = t.data;
            *size = t.size;
            return true;
        }
    }
    return false;
}
