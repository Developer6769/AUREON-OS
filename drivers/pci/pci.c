/*
 * drivers/pci/pci.c - Finding the devices on the PCI bus. See pci.h.
 *
 * A brute-force scan: every bus, every device, function 0, and the other
 * seven functions only for a device whose header says it has them. Reading
 * a missing function returns all ones, so the vendor ID 0xffff means
 * nothing is there. 256 buses * 32 devices is 8192 reads at least, which
 * is quick enough to do once at boot.
 */
#include "drivers/pci/pci.h"

#include "arch/x86_64/io.h"
#include "drivers/pci/iommu.h"
#include "drivers/pci/pci_config.h"
#include "lib/string.h"
#include "mm/pmm.h"
#include "mm/vmm.h"

#include <stddef.h>
#include <stdint.h>

static struct pci_function functions[PCI_MAX_FUNCTIONS];
static const struct pci_driver *owners[PCI_MAX_FUNCTIONS];
static size_t recorded = 0;

static uint32_t config_read(uint8_t bus, uint8_t device, uint8_t function, uint8_t offset)
{
    outl(PCI_CONFIG_ADDRESS, pci_config_address(bus, device, function, offset));
    return inl(PCI_CONFIG_DATA);
}

uint32_t pci_read32(const struct pci_function *f, uint8_t offset)
{
    return config_read(f->bus, f->device, f->function, offset);
}

void pci_write32(const struct pci_function *f, uint8_t offset, uint32_t value)
{
    outl(PCI_CONFIG_ADDRESS, pci_config_address(f->bus, f->device, f->function, offset));
    outl(PCI_CONFIG_DATA, value);
}

/* Where in configuration space capability `id` is, or 0. */
static uint8_t find_capability(const struct pci_function *f, uint8_t id)
{
    const uint32_t status = pci_read32(f, PCI_REG_COMMAND) >> 16;
    if ((status & PCI_STATUS_CAPABILITIES) == 0) {
        return 0;
    }
    uint8_t at = (uint8_t)(pci_read32(f, PCI_REG_CAPABILITIES) & 0xfc);
    /* 48 entries fit in the 192 bytes after the header: a longer list loops. */
    for (int seen = 0; at >= 0x40 && seen < 48; seen++) {
        const uint32_t head = pci_read32(f, at);
        if ((head & 0xff) == id) {
            return at;
        }
        at = (uint8_t)((head >> 8) & 0xfc);
    }
    return 0;
}

bool pci_enable_msi(const struct pci_function *f, uint8_t apic_id, uint8_t vector)
{
    const uint8_t at = find_capability(f, PCI_CAPABILITY_MSI);
    if (at == 0) {
        return false;
    }
    const uint32_t head = pci_read32(f, at);
    const uint32_t control = head >> 16;
    const bool wide = (control & PCI_MSI_64BIT) != 0;
    pci_write32(f, (uint8_t)(at + 4), 0xfee00000u | (uint32_t)apic_id << 12);
    if (wide) {
        pci_write32(f, (uint8_t)(at + 8), 0);
    }
    const uint8_t data_at = (uint8_t)(at + (wide ? 12 : 8));
    pci_write32(f, data_at, (pci_read32(f, data_at) & 0xffff0000u) | vector);
    /* One message (Multiple Message Enable 0), then on. */
    const uint32_t on = (control & ~PCI_MSI_MESSAGES) | PCI_MSI_ENABLE;
    pci_write32(f, at, (head & 0xffffu) | on << 16);
    return true;
}

uint64_t pci_memory_bar(const struct pci_function *f, unsigned int n)
{
    if (n > 5) {
        return 0;
    }
    const uint32_t low = pci_read32(f, (uint8_t)PCI_REG_BAR(n));
    if ((low & 1) != 0) {
        return 0;
    }
    uint64_t address = low & ~0xfu;
    if ((low & 6) == 4) { /* 64 bits wide: the next BAR is its upper half */
        if (n == 5) {
            return 0;
        }
        address |= (uint64_t)pci_read32(f, (uint8_t)PCI_REG_BAR(n + 1)) << 32;
    }
    return address;
}

bool pci_enable_msix(const struct pci_function *f, uint8_t apic_id, uint8_t vector)
{
    const uint8_t at = find_capability(f, PCI_CAPABILITY_MSIX);
    if (at == 0) {
        return false;
    }
    const uint32_t where = pci_read32(f, (uint8_t)(at + 4)); /* BAR in bits 0-2, offset */
    const uint64_t bar = pci_memory_bar(f, where & 7);
    if (bar == 0) {
        return false;
    }
    pci_write32(f, PCI_REG_COMMAND,
                (pci_read32(f, PCI_REG_COMMAND) & 0xffffu) | PCI_COMMAND_MEMORY);
    const uint64_t table = bar + (where & ~7u);
    volatile uint32_t *entry =
        (volatile uint32_t *)(uintptr_t)(vmm_map_mmio(table & ~0xfffull, 1) + (table & 0xfff));
    /* On with every entry masked, then entry 0 written and unmasked. */
    const uint32_t head = pci_read32(f, at);
    pci_write32(f, at, head | (PCI_MSIX_ENABLE | PCI_MSIX_FUNCTION_MASK) << 16);
    entry[3] = 1;
    entry[0] = 0xfee00000u | (uint32_t)apic_id << 12;
    entry[1] = 0;
    entry[2] = vector;
    entry[3] = 0;
    pci_write32(f, at, (head | PCI_MSIX_ENABLE << 16) & ~(PCI_MSIX_FUNCTION_MASK << 16));
    return true;
}

void pci_attach_drivers(const struct pci_driver *const *drivers, size_t count)
{
    for (size_t d = 0; d < count; d++) {
        for (size_t i = 0; i < recorded; i++) {
            bool matches = false;
            for (size_t m = 0; m < drivers[d]->match_count && !matches; m++) {
                matches = pci_matches(&drivers[d]->matches[m], &functions[i]);
            }
            if (matches && owners[i] == NULL && drivers[d]->attach(&functions[i])) {
                owners[i] = drivers[d];
            }
        }
    }
}

const struct pci_driver *pci_driver_of(const struct pci_function *function)
{
    for (size_t i = 0; i < recorded; i++) {
        if (&functions[i] == function) {
            return owners[i];
        }
    }
    return NULL;
}

void pci_enable(const struct pci_function *f, uint32_t command)
{
    /* The status bits in the upper half are cleared by writing 1: write 0. */
    pci_write32(f, PCI_REG_COMMAND,
                (pci_read32(f, PCI_REG_COMMAND) & 0xffffu) | command | PCI_COMMAND_NO_INTERRUPTS);
}

void *dma_alloc(const struct pci_function *f, unsigned int pages, uint64_t *address)
{
    *address = pmm_alloc_pages(pages);
    if (*address == PMM_NO_PAGE) {
        return NULL;
    }
    void *memory = pmm_physical_to_virtual(*address);
    memset(memory, 0, (size_t)pages * PMM_PAGE_SIZE);
    if (!iommu_map(f, *address, pages)) {
        dma_free(f, pages, *address);
        return NULL;
    }
    return memory;
}

void dma_free(const struct pci_function *f, unsigned int pages, uint64_t address)
{
    iommu_unmap(f, address, pages);
    for (unsigned int i = 0; i < pages; i++) {
        pmm_free_page(address + (uint64_t)i * PMM_PAGE_SIZE);
    }
}

/* Record the function if it answers; returns whether it did. */
static int probe(uint8_t bus, uint8_t device, uint8_t function, size_t *found, uint8_t *header_type)
{
    const uint32_t id = config_read(bus, device, function, PCI_REG_ID);
    if ((id & 0xffff) == PCI_VENDOR_NONE) {
        return 0;
    }
    const uint32_t class_register = config_read(bus, device, function, PCI_REG_CLASS);
    *header_type = (uint8_t)(config_read(bus, device, function, PCI_REG_HEADER) >> 16);
    if (recorded < PCI_MAX_FUNCTIONS) {
        owners[recorded] = NULL;
        functions[recorded++] = (struct pci_function){
            .bus = bus,
            .device = device,
            .function = function,
            .vendor_id = (uint16_t)id,
            .device_id = (uint16_t)(id >> 16),
            .class_code = (uint8_t)(class_register >> 24),
            .subclass = (uint8_t)(class_register >> 16),
            .prog_if = (uint8_t)(class_register >> 8),
            .revision = (uint8_t)class_register,
            .header_type = *header_type & PCI_HEADER_TYPE_MASK,
        };
    }
    (*found)++;
    return 1;
}

size_t pci_scan(void)
{
    size_t found = 0;
    recorded = 0;
    for (unsigned int bus = 0; bus < 256; bus++) {
        for (uint8_t device = 0; device < PCI_DEVICES_PER_BUS; device++) {
            uint8_t header_type;
            if (!probe((uint8_t)bus, device, 0, &found, &header_type)) {
                continue;
            }
            if ((header_type & PCI_HEADER_MULTIFUNCTION) == 0) {
                continue;
            }
            for (uint8_t function = 1; function < PCI_FUNCTIONS_PER_DEVICE; function++) {
                uint8_t ignored;
                (void)probe((uint8_t)bus, device, function, &found, &ignored);
            }
        }
    }
    return found;
}

size_t pci_function_count(void)
{
    return recorded;
}

const struct pci_function *pci_function_at(size_t index)
{
    return index < recorded ? &functions[index] : NULL;
}
