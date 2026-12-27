/*
 * kernel/power/acpi.c - The ACPI tables and the AML interpreter's view of the
 * machine. See acpi.h.
 */
#include "kernel/power/acpi.h"

#include "arch/x86_64/io.h"
#include "drivers/pci/pci.h"
#include "drivers/timer/pit.h"
#include "kernel/ui/console.h"
#include "lib/acpi/aml.h"
#include "lib/acpi/madt.h"
#include "lib/format.h"
#include "lib/string.h"
#include "mm/kheap.h"
#include "mm/pmm.h"
#include "mm/vmm.h"

#include <stddef.h>

#define PAGE       0x1000ull
#define MAX_TABLES 64

static bool ready;

/* ---- Physical memory ------------------------------------------------------ */

/* Pages outside the HHDM (firmware memory) mapped so far, by address. */
#define MAPPED_MAX 64
static struct {
    uint64_t physical, virtual_address;
} mapped[MAPPED_MAX];
static size_t mapped_count;

/* A pointer to one physical page, or NULL. */
static volatile uint8_t *physical_page(uint64_t page)
{
    const uint64_t hhdm = (uint64_t)(uintptr_t)pmm_physical_to_virtual(page);
    uint64_t physical, flags;
    if (vmm_translate(hhdm, &physical, &flags)) {
        return (volatile uint8_t *)(uintptr_t)hhdm;
    }
    for (size_t i = 0; i < mapped_count; i++) {
        if (mapped[i].physical == page) {
            return (volatile uint8_t *)(uintptr_t)mapped[i].virtual_address;
        }
    }
    if (mapped_count == MAPPED_MAX || page >= (1ull << 52)) {
        return NULL;
    }
    mapped[mapped_count].physical = page;
    mapped[mapped_count].virtual_address = vmm_map_mmio(page, 1);
    return (volatile uint8_t *)(uintptr_t)mapped[mapped_count++].virtual_address;
}

static bool copy_physical(void *out, uint64_t address, size_t length)
{
    uint8_t *o = out;
    while (length > 0) {
        const uint64_t page = address & ~(PAGE - 1);
        const size_t in_page = (size_t)(PAGE - (address - page));
        const size_t n = length < in_page ? length : in_page;
        volatile uint8_t *p = physical_page(page);
        if (p == NULL) {
            return false;
        }
        for (size_t i = 0; i < n; i++) {
            o[i] = p[address - page + i];
        }
        o += n;
        address += n;
        length -= n;
    }
    return true;
}

/* A table, copied into the heap: its header first, for the length. */
static uint8_t *read_table(uint64_t address, uint32_t *length)
{
    uint8_t header[36];
    if (address == 0 || !copy_physical(header, address, sizeof header)) {
        return NULL;
    }
    const uint32_t size = (uint32_t)header[4] | (uint32_t)header[5] << 8 |
                          (uint32_t)header[6] << 16 | (uint32_t)header[7] << 24;
    if (size < sizeof header || size > (16u << 20)) {
        return NULL;
    }
    uint8_t *table = kmalloc(size);
    if (table == NULL || !copy_physical(table, address, size)) {
        kfree(table);
        return NULL;
    }
    *length = size;
    return table;
}

static uint64_t le(const uint8_t *p, unsigned int n)
{
    uint64_t v = 0;
    for (unsigned int i = 0; i < n; i++) {
        v |= (uint64_t)p[i] << (8 * i);
    }
    return v;
}

/* A table's bytes sum to 0 (mod 256). */
static bool checksum_ok(const uint8_t *table, uint32_t length)
{
    uint8_t sum = 0;
    for (uint32_t i = 0; i < length; i++) {
        sum = (uint8_t)(sum + table[i]);
    }
    return sum == 0;
}

/* AML's SystemMemory regions reach firmware memory and device registers,
 * never RAM that the kernel runs in or allocates from: a crafted or buggy
 * DSDT must not be able to read or overwrite kernel memory. */
static unsigned long aml_memory_refused;

static bool aml_memory_allowed(uint64_t address, unsigned int bytes)
{
    if (pmm_is_kernel_ram(address, bytes)) {
        aml_memory_refused++;
        return false;
    }
    return true;
}

/* ---- The embedded controller ---------------------------------------------- */

#define EC_OUTPUT_FULL 0x01
#define EC_INPUT_FULL  0x02
#define EC_READ        0x80
#define EC_WRITE       0x81

static uint16_t ec_data, ec_command;
static bool ec_present;

static bool ec_wait(bool output)
{
    for (unsigned int i = 0; i < 100000; i++) {
        const uint8_t status = inb(ec_command);
        if (output ? (status & EC_OUTPUT_FULL) : !(status & EC_INPUT_FULL)) {
            return true;
        }
        io_wait();
    }
    return false;
}

static uint8_t ec_read(uint8_t address)
{
    if (!ec_present || !ec_wait(false)) {
        return 0xff;
    }
    outb(ec_command, EC_READ);
    if (!ec_wait(false)) {
        return 0xff;
    }
    outb(ec_data, address);
    if (!ec_wait(true)) {
        return 0xff;
    }
    return inb(ec_data);
}

static void ec_write(uint8_t address, uint8_t value)
{
    if (!ec_present || !ec_wait(false)) {
        return;
    }
    outb(ec_command, EC_WRITE);
    if (!ec_wait(false)) {
        return;
    }
    outb(ec_data, address);
    if (!ec_wait(false)) {
        return;
    }
    outb(ec_data, value);
    ec_wait(false);
}

/* The ports in an EC's _CRS: the first two I/O descriptors. */
static bool ec_ports_from_resources(const struct aml_value *crs)
{
    uint16_t ports[2];
    unsigned int found = 0;
    for (uint32_t i = 0; i < crs->length && found < 2;) {
        const uint8_t tag = crs->bytes[i];
        if (tag & 0x80) { /* large descriptor */
            if (i + 3 > crs->length) {
                break;
            }
            i += 3 + (uint32_t)le(&crs->bytes[i + 1], 2);
            continue;
        }
        const uint8_t type = (tag >> 3) & 0x0f, length = tag & 7;
        if (type == 0x0f || i + 1u + length > crs->length) {
            break;
        }
        if (type == 0x08 && length >= 7) { /* I/O port */
            ports[found++] = (uint16_t)le(&crs->bytes[i + 2], 2);
        } else if (type == 0x09 && length >= 3) { /* fixed I/O port */
            ports[found++] = (uint16_t)le(&crs->bytes[i + 1], 2) & 0x3ff;
        }
        i += 1u + length;
    }
    if (found < 2) {
        return false;
    }
    ec_data = ports[0];
    ec_command = ports[1];
    return true;
}

static struct aml_node *ec_node;

static bool find_ec(struct aml_node *device, void *context)
{
    (void)context;
    if (aml_device_is(device, "PNP0C09")) {
        ec_node = device;
        return false;
    }
    return true;
}

/* ---- What the interpreter asks for ---------------------------------------- */

static void *host_alloc(size_t size)
{
    return kzalloc(size);
}

static void host_free(void *pointer)
{
    kfree(pointer);
}

static uint64_t host_read(uint8_t space, uint32_t pci, uint64_t address, unsigned int bits)
{
    const unsigned int bytes = bits / 8;
    switch (space) {
    case AML_SPACE_MEMORY: {
        if (!aml_memory_allowed(address, bytes)) {
            return 0;
        }
        volatile uint8_t *p = physical_page(address & ~(PAGE - 1));
        if (p == NULL || (address & (PAGE - 1)) + bytes > PAGE) {
            return 0;
        }
        p += address & (PAGE - 1);
        switch (bytes) {
        case 1:
            return *p;
        case 2:
            return *(volatile uint16_t *)(uintptr_t)p;
        case 4:
            return *(volatile uint32_t *)(uintptr_t)p;
        default:
            return *(volatile uint64_t *)(uintptr_t)p;
        }
    }
    case AML_SPACE_IO:
        switch (bytes) {
        case 1:
            return inb((uint16_t)address);
        case 2:
            return inw((uint16_t)address);
        case 4:
            return inl((uint16_t)address);
        default:
            return inl((uint16_t)address) | (uint64_t)inl((uint16_t)(address + 4)) << 32;
        }
    case AML_SPACE_PCI: {
        if (address >= 256) {
            return 0;
        }
        const struct pci_function f = {
            .bus = (uint8_t)(pci >> 16), .device = (uint8_t)(pci >> 8), .function = (uint8_t)pci};
        uint64_t v = pci_read32(&f, (uint8_t)(address & ~3u));
        if (bytes == 8 || (address & 3) + bytes > 4) {
            v |= (uint64_t)pci_read32(&f, (uint8_t)((address & ~3u) + 4)) << 32;
        }
        v >>= 8 * (address & 3);
        return bytes == 8 ? v : v & ((1ull << bits) - 1);
    }
    case AML_SPACE_EC: {
        uint64_t v = 0;
        for (unsigned int i = 0; i < bytes; i++) {
            v |= (uint64_t)ec_read((uint8_t)(address + i)) << (8 * i);
        }
        return v;
    }
    default:
        return 0;
    }
}

static void host_write(uint8_t space, uint32_t pci, uint64_t address, unsigned int bits,
                       uint64_t value)
{
    const unsigned int bytes = bits / 8;
    switch (space) {
    case AML_SPACE_MEMORY: {
        if (!aml_memory_allowed(address, bytes)) {
            return;
        }
        volatile uint8_t *p = physical_page(address & ~(PAGE - 1));
        if (p == NULL || (address & (PAGE - 1)) + bytes > PAGE) {
            return;
        }
        p += address & (PAGE - 1);
        switch (bytes) {
        case 1:
            *p = (uint8_t)value;
            break;
        case 2:
            *(volatile uint16_t *)(uintptr_t)p = (uint16_t)value;
            break;
        case 4:
            *(volatile uint32_t *)(uintptr_t)p = (uint32_t)value;
            break;
        default:
            *(volatile uint64_t *)(uintptr_t)p = value;
            break;
        }
        return;
    }
    case AML_SPACE_IO:
        switch (bytes) {
        case 1:
            outb((uint16_t)address, (uint8_t)value);
            break;
        case 2:
            outw((uint16_t)address, (uint16_t)value);
            break;
        case 4:
            outl((uint16_t)address, (uint32_t)value);
            break;
        default:
            outl((uint16_t)address, (uint32_t)value);
            outl((uint16_t)(address + 4), (uint32_t)(value >> 32));
            break;
        }
        return;
    case AML_SPACE_PCI: {
        if (address >= 256 || bytes > 4 || (address & 3) + bytes > 4) {
            return;
        }
        const struct pci_function f = {
            .bus = (uint8_t)(pci >> 16), .device = (uint8_t)(pci >> 8), .function = (uint8_t)pci};
        const uint8_t aligned = (uint8_t)(address & ~3u);
        const unsigned int shift = 8 * (address & 3);
        const uint32_t mask = bytes == 4 ? 0xffffffffu : ((1u << bits) - 1) << shift;
        const uint32_t old = bytes == 4 ? 0 : pci_read32(&f, aligned);
        pci_write32(&f, aligned, (old & ~mask) | (((uint32_t)value << shift) & mask));
        return;
    }
    case AML_SPACE_EC:
        for (unsigned int i = 0; i < bytes; i++) {
            ec_write((uint8_t)(address + i), (uint8_t)(value >> (8 * i)));
        }
        return;
    default:
        return;
    }
}

static void host_stall_us(uint64_t us)
{
    for (uint64_t i = 0; i < us; i++) {
        io_wait(); /* about a microsecond */
    }
}

static void host_sleep_ms(uint64_t ms)
{
    host_stall_us(ms * 1000);
}

static uint64_t host_timer(void)
{
    return pit_ticks() * pit_tick_length_ns() / 100;
}

static const struct aml_host host = {
    host_alloc, host_free, host_read, host_write, host_sleep_ms, host_stall_us, host_timer,
};

/* ---- Starting ----------------------------------------------------------- */

static void write_dec(uint64_t n)
{
    char text[24];
    format_dec_u64(text, sizeof text, n);
    console_write(text);
}

static void write_hex(uint64_t n)
{
    char text[24];
    format_hex_u64(text, sizeof text, n, 1); /* "0x" included */
    console_write(text);
}

/* The MADT: processors and interrupt controllers. */
static struct madt_info madt;
static bool madt_found;

static void report_madt(bool ok)
{
    if (!ok) {
        console_write("[acpi] MADT malformed or bad checksum: ignored\n");
        return;
    }
    size_t enabled = 0;
    for (size_t i = 0; i < madt.cpu_count; i++) {
        enabled += madt.cpus[i].enabled;
    }
    console_write("[acpi] MADT: ");
    write_dec(enabled);
    console_write(enabled == 1 ? " CPU, " : " CPUs, ");
    write_dec(madt.ioapic_count);
    console_write(madt.ioapic_count == 1 ? " I/O APIC" : " I/O APICs");
    if (madt.ioapic_count > 0) {
        console_write(" (first at ");
        write_hex(madt.ioapics[0].address);
        console_write(")");
    }
    console_write(", ");
    write_dec(madt.override_count);
    console_write(" IRQ overrides; local APIC at ");
    write_hex(madt.lapic_address);
    console_write("\n");
}

const struct madt_info *acpi_madt(void)
{
    return madt_found ? &madt : NULL;
}
bool acpi_ready(void)
{
    return ready;
}

/* The root table (XSDT or RSDT) and its entries, or NULL. */
static uint8_t *read_root(uint64_t rsdp_address, size_t *count, unsigned int *entry)
{
    if (rsdp_address == 0) {
        return NULL;
    }
    const uint64_t hhdm = (uint64_t)(uintptr_t)pmm_physical_to_virtual(0);
    const uint64_t rsdp_physical = rsdp_address >= hhdm ? rsdp_address - hhdm : rsdp_address;
    uint8_t rsdp[36];
    if (!copy_physical(rsdp, rsdp_physical, 20) || memcmp(rsdp, "RSD PTR ", 8) != 0) {
        return NULL;
    }
    bool extended = rsdp[15] >= 2 && copy_physical(rsdp, rsdp_physical, 36) && le(rsdp + 24, 8);
    uint32_t root_length;
    uint8_t *root = read_table(extended ? le(rsdp + 24, 8) : le(rsdp + 16, 4), &root_length);
    if (root == NULL || memcmp(root, extended ? "XSDT" : "RSDT", 4) != 0 ||
        !checksum_ok(root, root_length)) {
        console_write("[acpi] root table malformed or bad checksum: ACPI not used\n");
        kfree(root);
        return NULL;
    }
    *entry = extended ? 8 : 4;
    *count = (root_length - 36) / *entry;
    if (*count > MAX_TABLES) {
        *count = MAX_TABLES;
    }
    return root;
}

uint8_t *acpi_copy_table(uint64_t rsdp_address, const char *signature, uint32_t *length)
{
    size_t count;
    unsigned int entry;
    uint8_t *table = NULL;
    uint8_t *root = read_root(rsdp_address, &count, &entry);
    for (size_t i = 0; root != NULL && table == NULL && i < count; i++) {
        uint8_t header[36];
        const uint64_t address = le(root + 36 + i * entry, entry);
        if (copy_physical(header, address, sizeof header) && memcmp(header, signature, 4) == 0) {
            table = read_table(address, length);
        }
    }
    kfree(root);
    return table;
}

bool acpi_init(uint64_t rsdp_address)
{
    size_t count;
    unsigned int entry;
    uint8_t *root = read_root(rsdp_address, &count, &entry);
    if (root == NULL) {
        return false;
    }
    /* The FADT names the DSDT; the SSDTs come after it, in table order. */
    uint8_t *dsdt = NULL, *ecdt = NULL;
    uint32_t dsdt_length = 0, ecdt_length = 0;
    for (size_t i = 0; i < count; i++) {
        uint8_t header[36];
        const uint64_t address = le(root + 36 + i * entry, entry);
        if (!copy_physical(header, address, sizeof header)) {
            continue;
        }
        if (memcmp(header, "FACP", 4) == 0 && dsdt == NULL) {
            uint32_t length;
            uint8_t *fadt = read_table(address, &length);
            if (fadt == NULL || length < 44 || !checksum_ok(fadt, length)) {
                kfree(fadt);
                continue;
            }
            const uint64_t x_dsdt = length >= 148 ? le(fadt + 140, 8) : 0;
            dsdt = read_table(x_dsdt != 0 ? x_dsdt : le(fadt + 40, 4), &dsdt_length);
            kfree(fadt);
        } else if (memcmp(header, "APIC", 4) == 0 && !madt_found) {
            uint32_t length;
            uint8_t *table = read_table(address, &length);
            madt_found = table != NULL && madt_parse(table, length, &madt);
            kfree(table);
            report_madt(madt_found);
        } else if (memcmp(header, "ECDT", 4) == 0 && ecdt == NULL) {
            ecdt = read_table(address, &ecdt_length);
        }
    }
    if (dsdt == NULL || memcmp(dsdt, "DSDT", 4) != 0) {
        kfree(dsdt);
        kfree(ecdt);
        kfree(root);
        return false;
    }
    aml_init(&host);
    aml_load_table(dsdt, dsdt_length); /* kept: methods run from it */
    size_t ssdts = 0;
    for (size_t i = 0; i < count; i++) {
        uint8_t header[36];
        const uint64_t address = le(root + 36 + i * entry, entry);
        if (!copy_physical(header, address, sizeof header) || memcmp(header, "SSDT", 4) != 0) {
            continue;
        }
        uint32_t length;
        uint8_t *ssdt = read_table(address, &length);
        if (ssdt != NULL && memcmp(ssdt, "SSDT", 4) == 0) {
            aml_load_table(ssdt, length); /* kept: methods run from it */
            ssdts++;
        } else {
            kfree(ssdt);
        }
    }
    kfree(root);
    ready = true;
    console_write("[acpi] DSDT and ");
    write_dec(ssdts);
    console_write(ssdts == 1 ? " SSDT: " : " SSDTs: ");
    write_dec(aml_node_count());
    console_write(" objects\n");

    /* The embedded controller: from the ECDT, or the namespace's device. */
    aml_for_each_device(find_ec, NULL);
    if (ecdt != NULL && ecdt_length >= 64) {
        ec_command = (uint16_t)le(ecdt + 40, 8);
        ec_data = (uint16_t)le(ecdt + 52, 8);
        ec_present = ec_command != 0 && ec_data != 0;
    } else if (ec_node != NULL) {
        struct aml_value crs;
        if (aml_eval(ec_node, "_CRS", NULL, 0, &crs) && crs.type == AML_BUFFER) {
            ec_present = ec_ports_from_resources(&crs);
        }
    }
    kfree(ecdt);
    aml_release();
    if (ec_present) {
        console_write("[acpi] embedded controller at ports ");
        write_hex(ec_data);
        console_write(", ");
        write_hex(ec_command);
        console_write("\n");
    }

    aml_initialize_devices();
    if (ec_present && ec_node != NULL) {
        /* Tell the firmware that the EC's address space works now. */
        struct aml_value args[2], result;
        memset(args, 0, sizeof args);
        args[0].type = args[1].type = AML_INTEGER;
        args[0].integer = AML_SPACE_EC;
        args[1].integer = 1;
        if (aml_find(ec_node, "_REG") != NULL) {
            aml_eval(ec_node, "_REG", args, 2, &result);
        }
        aml_release();
    }
    return true;
}
