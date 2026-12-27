/*
 * drivers/pci/iommu.c - DMA isolation with Intel VT-d. See iommu.h.
 *
 * The unit finds a device's page table by the requester id its accesses
 * carry: a root table indexed by bus, then a context table indexed by device
 * and function. Tables and registers are those of the Intel Virtualization
 * Technology for Directed I/O specification ("legacy mode": a second-level
 * page table per device). Every device has a domain of its own.
 */
#include "drivers/pci/iommu.h"

#include "arch/x86_64/idt.h"
#include "arch/x86_64/irq.h"
#include "arch/x86_64/lapic.h"
#include "arch/x86_64/spinlock.h"
#include "drivers/pci/pci.h"
#include "drivers/timer/pit.h"
#include "kernel/panic.h"
#include "kernel/ui/console.h"
#include "lib/acpi/dmar.h"
#include "lib/format.h"
#include "lib/string.h"
#include "mm/pmm.h"
#include "mm/vmm.h"

#define REG_CAP     0x08 /* 64 bits */
#define REG_ECAP    0x10 /* 64 bits */
#define REG_GCMD    0x18
#define REG_GSTS    0x1c
#define REG_RTADDR  0x20 /* 64 bits */
#define REG_CCMD    0x28 /* 64 bits */
#define REG_FSTS    0x34
#define REG_FECTL   0x38
#define REG_FEDATA  0x3c
#define REG_FEADDR  0x40
#define REG_FEUADDR 0x44

#define CAP_WRITE_FLUSH (1ull << 4)
#define CAP_39_BIT      (1ull << 9)
#define CAP_48_BIT      (1ull << 10)

#define GCMD_TRANSLATE   (1u << 31)
#define GCMD_ROOT        (1u << 30)
#define GCMD_WRITE_FLUSH (1u << 27)
/* The bits of GSTS that say what is on, to be kept when writing GCMD. */
#define GSTS_KEEP 0x96ffffffu

#define CCMD_INVALIDATE  (1ull << 63)
#define CCMD_GLOBAL      (1ull << 61)
#define IOTLB_INVALIDATE (1ull << 63)
#define IOTLB_GLOBAL     (1ull << 60)
#define IOTLB_DRAIN      (3ull << 48) /* reads and writes on their way */

#define FSTS_OVERFLOW (1u << 0)
#define FECTL_MASK    (1u << 31)
#define FAULT_VALID   (1u << 31)
#define FAULT_READ    (1u << 30)

#define ENTRY_PRESENT 1ull
#define ENTRY_RW      3ull
#define ADDRESS_MASK  0x000ffffffffff000ull

#define PAGE            4096ull
#define REPORTS_MAX     8 /* faults written to the log; the rest are counted */
#define TABLE_ENTRIES   512
#define DOMAIN_OF(slot) ((uint64_t)(slot) + 1) /* 0 is reserved on some units */

static volatile uint8_t *registers;
static uint64_t capabilities;
static uint32_t iotlb_offset;
static unsigned int levels;
static uint64_t root_table;
/* A device's page table: its root by the function's place in the scan. */
static uint64_t domains[PCI_MAX_FUNCTIONS];
static struct spinlock iommu_lock = SPINLOCK_INIT("iommu: lock taken twice on one CPU");
static bool active;
static uint64_t blocked;

static uint32_t read_reg(uint32_t offset)
{
    return *(volatile uint32_t *)(volatile void *)(registers + offset);
}

static void write_reg(uint32_t offset, uint32_t value)
{
    *(volatile uint32_t *)(volatile void *)(registers + offset) = value;
}

static uint64_t read_reg64(uint32_t offset)
{
    return *(volatile uint64_t *)(volatile void *)(registers + offset);
}

static void write_reg64(uint32_t offset, uint64_t value)
{
    *(volatile uint64_t *)(volatile void *)(registers + offset) = value;
}

/* Wait until `bit` of a 64-bit register is clear. It is hardware that
 * answers in microseconds; one that never does leaves DMA in an unknown
 * state, so nothing goes on. */
static bool wait_clear(uint32_t offset, uint64_t bit)
{
    for (unsigned int i = 0; i < 100000000; i++) {
        if ((read_reg64(offset) & bit) == 0) {
            return true;
        }
        __asm__ volatile("pause");
    }
    return false;
}

static bool command(uint32_t bit)
{
    write_reg(REG_GCMD, (read_reg(REG_GSTS) & GSTS_KEEP) | bit);
    for (unsigned int i = 0; i < 100000000; i++) {
        /* The write buffer's bit is set while it works, the others stay. */
        if (((read_reg(REG_GSTS) & bit) != 0) == (bit != GCMD_WRITE_FLUSH)) {
            return true;
        }
        __asm__ volatile("pause");
    }
    return false;
}

/* Forget what the unit cached of the tables. */
static bool invalidate(void)
{
    if ((capabilities & CAP_WRITE_FLUSH) != 0 && !command(GCMD_WRITE_FLUSH)) {
        return false;
    }
    write_reg64(REG_CCMD, CCMD_INVALIDATE | CCMD_GLOBAL);
    if (!wait_clear(REG_CCMD, CCMD_INVALIDATE)) {
        return false;
    }
    write_reg64(iotlb_offset, IOTLB_INVALIDATE | IOTLB_GLOBAL | IOTLB_DRAIN);
    return wait_clear(iotlb_offset, IOTLB_INVALIDATE);
}

/* Set a table entry where a unit that does not look into the CPU's caches
 * sees it. */
static void set_entry(uint64_t *entry, uint64_t value)
{
    *(volatile uint64_t *)entry = value;
    __asm__ volatile("mfence; clflush %0; mfence" : "+m"(*entry));
}

/* A zeroed page for a table, or PMM_NO_PAGE. */
static uint64_t new_table(void)
{
    const uint64_t page = pmm_alloc_page();
    if (page != PMM_NO_PAGE) {
        uint64_t *entries = pmm_physical_to_virtual(page);
        for (size_t i = 0; i < TABLE_ENTRIES; i++) {
            entries[i] = 0;
        }
        for (size_t i = 0; i < TABLE_ENTRIES; i += 8) {
            __asm__ volatile("clflush %0" : "+m"(entries[i]));
        }
        __asm__ volatile("mfence" ::: "memory");
    }
    return page;
}

/* The page table entry for `address` in the table at `table`, its tables
 * made on the way if `create`; NULL if they are not there. */
static uint64_t *find_entry(uint64_t table, uint64_t address, bool create)
{
    for (unsigned int level = levels - 1;; level--) {
        uint64_t *entries = pmm_physical_to_virtual(table);
        uint64_t *entry = &entries[(address >> (12 + 9 * level)) % TABLE_ENTRIES];
        if (level == 0) {
            return entry;
        }
        if ((*entry & ENTRY_RW) == 0) {
            const uint64_t next = create ? new_table() : PMM_NO_PAGE;
            if (next == PMM_NO_PAGE) {
                return NULL;
            }
            set_entry(entry, next | ENTRY_RW);
        }
        table = *entry & ADDRESS_MASK;
    }
}

/* Make the device's page table and point the unit at it. */
static bool make_domain(const struct pci_function *f, size_t slot)
{
    uint64_t *root = pmm_physical_to_virtual(root_table);
    uint64_t *bus = &root[2 * f->bus];
    if ((*bus & ENTRY_PRESENT) == 0) {
        const uint64_t contexts = new_table();
        if (contexts == PMM_NO_PAGE) {
            return false;
        }
        set_entry(bus, contexts | ENTRY_PRESENT);
    }
    domains[slot] = new_table();
    if (domains[slot] == PMM_NO_PAGE) {
        return false;
    }
    uint64_t *contexts = pmm_physical_to_virtual(*bus & ADDRESS_MASK);
    uint64_t *context = &contexts[2 * (f->device * 8u + f->function)];
    set_entry(&context[1], DOMAIN_OF(slot) << 8 | (levels - 2));
    set_entry(&context[0], domains[slot] | ENTRY_PRESENT);
    return true;
}

static bool map(const struct pci_function *f, uint64_t address, uint64_t pages)
{
    const uint64_t end = 1ull << (12 + 9 * levels);
    if (address >= end || pages > (end - address) / PAGE) {
        return false;
    }
    size_t slot = 0;
    while (slot < pci_function_count() && pci_function_at(slot) != f) {
        slot++;
    }
    if (slot == pci_function_count() || (domains[slot] == 0 && !make_domain(f, slot))) {
        return false;
    }
    for (uint64_t i = 0; i < pages; i++) {
        uint64_t *entry = find_entry(domains[slot], address + i * PAGE, true);
        if (entry == NULL) {
            return false;
        }
        set_entry(entry, (address + i * PAGE) | ENTRY_RW);
    }
    return invalidate();
}

static void unmap(const struct pci_function *f, uint64_t address, uint64_t pages)
{
    size_t slot = 0;
    while (slot < pci_function_count() && pci_function_at(slot) != f) {
        slot++;
    }
    if (slot == pci_function_count() || domains[slot] == 0) {
        return;
    }
    for (uint64_t i = 0; i < pages; i++) {
        uint64_t *entry = find_entry(domains[slot], address + i * PAGE, false);
        if (entry != NULL) {
            set_entry(entry, 0);
        }
    }
    /* The caller hands the pages to someone else next. */
    if (!invalidate()) {
        panic("iommu: the unit does not forget pages taken from a device");
    }
}

bool iommu_map(const struct pci_function *function, uint64_t address, uint64_t pages)
{
    if (!active) {
        return true;
    }
    const bool enabled = spin_lock_irqsave(&iommu_lock);
    const bool ok = map(function, address, pages);
    if (!ok) {
        unmap(function, address, pages);
    }
    spin_unlock_irqrestore(&iommu_lock, enabled);
    return ok;
}

void iommu_unmap(const struct pci_function *function, uint64_t address, uint64_t pages)
{
    if (active) {
        const bool enabled = spin_lock_irqsave(&iommu_lock);
        unmap(function, address, pages);
        spin_unlock_irqrestore(&iommu_lock, enabled);
    }
}

static void write_hex(uint64_t value, unsigned int digits)
{
    char text[FORMAT_HEX_U64_BUFFER_SIZE];
    format_hex_u64(text, sizeof text, value, digits);
    console_write(text);
}

static void fault_interrupt(struct interrupt_frame *frame)
{
    (void)frame;
    const uint32_t count = (uint32_t)(capabilities >> 40 & 0xff) + 1;
    const uint32_t base = (uint32_t)(capabilities >> 24 & 0x3ff) * 16;
    const bool enabled = spin_lock_irqsave(&iommu_lock);
    for (uint32_t i = 0; i < count; i++) {
        const uint32_t record = base + 16 * i;
        const uint32_t high = read_reg(record + 12);
        if ((high & FAULT_VALID) == 0) {
            continue;
        }
        const uint32_t source = read_reg(record + 8) & 0xffff;
        const uint64_t address = read_reg64(record) & ~(PAGE - 1);
        write_reg(record + 12, FAULT_VALID); /* written 1 to clear */
        blocked++;
        if (blocked > REPORTS_MAX) {
            continue;
        }
        console_write("[iommu] blocked: device ");
        write_hex(source, 4); /* bus, then device and function */
        console_write((high & FAULT_READ) != 0 ? " reading " : " writing ");
        write_hex(address, 16);
        console_write(", reason ");
        write_hex(high & 0xff, 2);
        console_putc('\n');
    }
    write_reg(REG_FSTS, FSTS_OVERFLOW);
    if (blocked > REPORTS_MAX) {
        /* A device that goes on would keep the CPU here. */
        write_reg(REG_FECTL, FECTL_MASK);
        console_write("[iommu] too many blocked accesses: no more are reported\n");
    }
    spin_unlock_irqrestore(&iommu_lock, enabled);
}

static bool refuse(const char *why)
{
    console_write("[iommu] ");
    console_write(why);
    console_write(": devices can reach all memory\n");
    return false;
}

/* The function a reserved range is for, through the bridges on its path. */
static const struct pci_function *reserved_device(const struct dmar_reserved *r)
{
    uint8_t bus = r->start_bus;
    for (unsigned int step = 0; step < r->path_length; step++) {
        const struct pci_function *found = NULL;
        for (size_t i = 0; i < pci_function_count() && found == NULL; i++) {
            const struct pci_function *f = pci_function_at(i);
            if (f->bus == bus && f->device == r->path[step].device &&
                f->function == r->path[step].function) {
                found = f;
            }
        }
        if (found == NULL || step + 1u == r->path_length) {
            return found;
        }
        bus = (uint8_t)(pci_read32(found, PCI_REG_BUSES) >> 8);
    }
    return NULL;
}

bool iommu_init(const uint8_t *dmar, size_t length)
{
    static struct dmar_info info;
    if (!dmar_parse(dmar, length, &info)) {
        return refuse("DMAR table malformed or bad checksum");
    }
    if (info.unit_address == 0 || (info.unit_address & (PAGE - 1)) != 0 ||
        pmm_is_kernel_ram(info.unit_address, PAGE)) {
        return refuse("no unit for all PCI devices");
    }
    registers = (volatile uint8_t *)(uintptr_t)vmm_map_mmio(info.unit_address, 1);
    capabilities = read_reg64(REG_CAP);
    levels = (capabilities & CAP_48_BIT) != 0 ? 4 : (capabilities & CAP_39_BIT) != 0 ? 3 : 0;
    const uint32_t faults = (uint32_t)(capabilities >> 24 & 0x3ff) * 16 +
                            16 * ((uint32_t)(capabilities >> 40 & 0xff) + 1);
    iotlb_offset = (uint32_t)(read_reg64(REG_ECAP) >> 8 & 0x3ff) * 16 + 8;
    if (levels == 0 || (capabilities & 7) == 0 /* 16 domains */) {
        return refuse("the unit has no page tables of a size supported");
    }
    /* Its registers may go on past the first page. */
    const uint32_t bytes = faults > iotlb_offset + 8 ? faults : iotlb_offset + 8;
    if (bytes > PAGE) {
        registers = (volatile uint8_t *)(uintptr_t)vmm_map_mmio(
            info.unit_address, (unsigned int)((bytes + PAGE - 1) / PAGE));
    }
    root_table = new_table();
    if (root_table == PMM_NO_PAGE) {
        return refuse("out of memory");
    }
    if ((read_reg(REG_GSTS) & GCMD_TRANSLATE) != 0) {
        return refuse("firmware left the unit on");
    }
    write_reg64(REG_RTADDR, root_table);
    if (!command(GCMD_ROOT) || !invalidate()) {
        return refuse("the unit does not answer");
    }
    active = true;
    size_t kept = 0;
    for (size_t i = 0; i < info.reserved_count; i++) {
        const struct dmar_reserved *r = &info.reserved[i];
        const struct pci_function *f = reserved_device(r);
        const uint64_t first = r->base & ~(PAGE - 1);
        /* Never the kernel's own memory, whatever the table says. */
        if (f != NULL && !pmm_is_kernel_ram(first, r->limit - first + 1) &&
            iommu_map(f, first, (r->limit - first) / PAGE + 1)) {
            kept++;
        }
    }
    irq_register(IDT_IRQ_IOMMU, fault_interrupt);
    write_reg(REG_FEDATA, IDT_IRQ_BASE + IDT_IRQ_IOMMU);
    write_reg(REG_FEADDR, 0xfee00000u | (uint32_t)lapic_id() << 12);
    write_reg(REG_FEUADDR, 0);
    write_reg(REG_FECTL, 0);
    if (!command(GCMD_TRANSLATE)) {
        active = false;
        return refuse("the unit does not start");
    }
    char number[FORMAT_DEC_U64_BUFFER_SIZE];
    console_write("[iommu] VT-d on: devices reach only the memory their drivers give them (");
    format_dec_u64(number, sizeof number, 12 + 9 * levels);
    console_write(number);
    console_write("-bit addresses, ");
    format_dec_u64(number, sizeof number, kept);
    console_write(number);
    console_write(" ranges reserved by firmware)\n");
    return true;
}

bool iommu_active(void)
{
    return active;
}

uint64_t iommu_blocked_count(void)
{
    return blocked;
}

/* ---- Self-test ------------------------------------------------------------ */

#define EDU_DMA_SOURCE 0x80
#define EDU_DMA_TARGET 0x88
#define EDU_DMA_COUNT  0x90
#define EDU_DMA_START  0x98
#define EDU_BUFFER     0x40000 /* the device's own memory, as it numbers it */

static void edu_copy(volatile uint8_t *edu, uint64_t from, uint64_t to, bool to_memory)
{
    *(volatile uint64_t *)(volatile void *)(edu + EDU_DMA_SOURCE) = from;
    *(volatile uint64_t *)(volatile void *)(edu + EDU_DMA_TARGET) = to;
    *(volatile uint64_t *)(volatile void *)(edu + EDU_DMA_COUNT) = 64;
    *(volatile uint64_t *)(volatile void *)(edu + EDU_DMA_START) = to_memory ? 3 : 1;
    const uint64_t deadline = pit_ticks() + 200;
    while ((*(volatile uint64_t *)(volatile void *)(edu + EDU_DMA_START) & 1) != 0) {
        if (pit_ticks() > deadline) {
            panic("iommu: the test device does not finish");
        }
        __asm__ volatile("pause");
    }
}

void iommu_self_test(void)
{
    static const struct pci_match edu_match = PCI_MATCH_DEVICE(0x1234, 0x11e8);
    const struct pci_function *f = NULL;
    for (size_t i = 0; i < pci_function_count(); i++) {
        if (pci_matches(&edu_match, pci_function_at(i))) {
            f = pci_function_at(i);
        }
    }
    if (!active || f == NULL) {
        return;
    }
    volatile uint8_t *edu = (volatile uint8_t *)(uintptr_t)vmm_map_mmio(pci_memory_bar(f, 0), 1);
    pci_enable(f, PCI_COMMAND_MEMORY | PCI_COMMAND_BUS_MASTER);
    uint64_t given_address;
    uint8_t *given = dma_alloc(f, 1, &given_address);
    const uint64_t other_address = pmm_alloc_page();
    if (given == NULL || other_address == PMM_NO_PAGE) {
        panic("iommu: no memory for the self-test");
    }
    uint8_t *other = pmm_physical_to_virtual(other_address);
    memset(given, 0xa5, 64);
    memset(other, 0x11, 64);
    edu_copy(edu, given_address, EDU_BUFFER, false);
    edu_copy(edu, EDU_BUFFER, given_address + 2048, true);
    if (memcmp(given, given + 2048, 64) != 0 || blocked != 0) {
        panic("iommu: a device cannot use the memory it was given");
    }
    edu_copy(edu, EDU_BUFFER, other_address, true);
    for (size_t i = 0; i < 64; i++) {
        if (other[i] != 0x11) {
            panic("iommu: a device wrote to memory it was not given");
        }
    }
    const uint64_t deadline = pit_ticks() + 100;
    while (__atomic_load_n(&blocked, __ATOMIC_RELAXED) == 0) {
        if (pit_ticks() > deadline) {
            panic("iommu: a blocked access was not reported");
        }
        __asm__ volatile("pause");
    }
    /* Given, then taken back: blocked again. */
    dma_free(f, 1, given_address);
    memset(given, 0x22, 64);
    edu_copy(edu, EDU_BUFFER, given_address, true);
    if (given[0] != 0x22) {
        panic("iommu: a device wrote to memory it had given back");
    }
    pmm_free_page(other_address);
    console_write("[iommu] self-test: a device wrote where it may, and nowhere else\n");
}
