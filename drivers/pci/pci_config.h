/*
 * drivers/pci/pci_config.h - PCI configuration space: addresses and fields.
 *
 * Every PCI function has 256 bytes of configuration registers. The legacy
 * access method writes an address to port 0xcf8 (PCI_CONFIG_ADDRESS) and
 * then reads the 32-bit register at port 0xcfc (PCI_CONFIG_DATA). The
 * address is:
 *
 *   bit  31     enable (must be set)
 *   bits 23-16  bus       (0-255)
 *   bits 15-11  device    (0-31)
 *   bits 10-8   function  (0-7)
 *   bits 7-2    register  (offset / 4; the low two bits are always 0)
 *
 * Pure computation with no hardware access, also compiled into the host-side
 * unit tests (tests/unit/test_pci.c).
 */
#ifndef AUREON_DRIVERS_PCI_PCI_CONFIG_H
#define AUREON_DRIVERS_PCI_PCI_CONFIG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PCI_CONFIG_ADDRESS 0xcf8
#define PCI_CONFIG_DATA    0xcfc

#define PCI_DEVICES_PER_BUS      32
#define PCI_FUNCTIONS_PER_DEVICE 8

/* Register offsets used by the bus scan. */
#define PCI_REG_ID     0x00 /* vendor ID (low 16 bits), device ID (high) */
#define PCI_REG_CLASS  0x08 /* revision, prog IF, subclass, class (high byte) */
#define PCI_REG_HEADER 0x0c /* header type in bits 23-16 */

#define PCI_VENDOR_NONE          0xffff /* read when no function answers */
#define PCI_HEADER_MULTIFUNCTION 0x80   /* bit 7 of the header type */
#define PCI_HEADER_TYPE_MASK     0x7f
#define PCI_HEADER_BRIDGE        0x01 /* PCI-to-PCI bridge */

/* The value to write to PCI_CONFIG_ADDRESS for this register. Out-of-range
 * device and function numbers are masked to their fields. */
static inline uint32_t pci_config_address(uint8_t bus, uint8_t device, uint8_t function,
                                          uint8_t offset)
{
    return 0x80000000u | ((uint32_t)bus << 16) | ((uint32_t)(device & 0x1f) << 11) |
           ((uint32_t)(function & 0x07) << 8) | (offset & 0xfcu);
}

struct pci_function {
    uint8_t bus, device, function;
    uint16_t vendor_id, device_id;
    uint8_t class_code, subclass, prog_if, revision;
    uint8_t header_type; /* without the multifunction bit */
};

/* What a driver takes: one device by its ids, or, with vendor_id
 * PCI_VENDOR_NONE, every device of a class. */
struct pci_match {
    uint16_t vendor_id, device_id;
    uint8_t class_code, subclass, prog_if;
};

#define PCI_MATCH_DEVICE(vendor, device)                                                           \
    {                                                                                              \
        .vendor_id = (vendor), .device_id = (device)                                               \
    }
#define PCI_MATCH_CLASS(class_, subclass_, prog_if_)                                               \
    {                                                                                              \
        .vendor_id = PCI_VENDOR_NONE, .class_code = (class_), .subclass = (subclass_),             \
        .prog_if = (prog_if_)                                                                      \
    }

bool pci_matches(const struct pci_match *match, const struct pci_function *function);

/* Bytes pci_describe() needs at most: "bb:dd.f vvvv:dddd " plus the longest
 * class name and the NUL. */
#define PCI_DESCRIPTION_SIZE 48

/*
 * Describe a function in one line, as "00:1f.2 8086:2922 SATA controller":
 * bus:device.function, vendor:device ID, class name. Writes at most
 * `size` bytes, NUL included; truncates if `size` is too small.
 */
void pci_describe(const struct pci_function *function, char *out, size_t size);

/* A short name for a PCI class and subclass, such as "SATA controller", or
 * for an unknown subclass the class's name, or "unknown device". */
const char *pci_class_name(uint8_t class_code, uint8_t subclass);

#endif /* AUREON_DRIVERS_PCI_PCI_CONFIG_H */
