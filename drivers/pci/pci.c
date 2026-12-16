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
#include "drivers/pci/pci_config.h"

#include <stddef.h>
#include <stdint.h>

static struct pci_function functions[PCI_MAX_FUNCTIONS];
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

const struct pci_function *pci_find_class(uint8_t class_code, uint8_t subclass, uint8_t prog_if)
{
    for (size_t i = 0; i < recorded; i++) {
        if (functions[i].class_code == class_code && functions[i].subclass == subclass &&
            functions[i].prog_if == prog_if) {
            return &functions[i];
        }
    }
    return NULL;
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
