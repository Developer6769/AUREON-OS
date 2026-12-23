/*
 * drivers/pci/pci_class.c - Names for PCI device classes. See pci_config.h.
 *
 * Only the classes a PC commonly has; anything else falls back to its class
 * name or to "unknown device". The codes are from the PCI specification's
 * class code table.
 */
#include "drivers/pci/pci_config.h"

#include <stddef.h>
#include <stdint.h>

#define ANY_SUBCLASS 0xff

struct class_name {
    uint8_t class_code;
    uint8_t subclass; /* ANY_SUBCLASS: the name for the class as a whole */
    const char *name;
};

static const struct class_name names[] = {
    {0x01, 0x01, "IDE controller"},
    {0x01, 0x06, "SATA controller"},
    {0x01, 0x08, "NVMe controller"},
    {0x01, ANY_SUBCLASS, "storage controller"},
    {0x02, 0x00, "Ethernet controller"},
    {0x02, ANY_SUBCLASS, "network controller"},
    {0x03, 0x00, "VGA controller"},
    {0x03, ANY_SUBCLASS, "display controller"},
    {0x04, 0x03, "audio device"},
    {0x04, ANY_SUBCLASS, "multimedia controller"},
    {0x05, ANY_SUBCLASS, "memory controller"},
    {0x06, 0x00, "host bridge"},
    {0x06, 0x01, "ISA bridge"},
    {0x06, 0x04, "PCI bridge"},
    {0x06, ANY_SUBCLASS, "bridge"},
    {0x07, ANY_SUBCLASS, "communication controller"},
    {0x08, ANY_SUBCLASS, "system peripheral"},
    {0x09, ANY_SUBCLASS, "input device controller"},
    {0x0c, 0x03, "USB controller"},
    {0x0c, 0x05, "SMBus controller"},
    {0x0c, ANY_SUBCLASS, "serial bus controller"},
};

const char *pci_class_name(uint8_t class_code, uint8_t subclass)
{
    const char *class_only = NULL;
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        if (names[i].class_code != class_code) {
            continue;
        }
        if (names[i].subclass == subclass) {
            return names[i].name;
        }
        if (names[i].subclass == ANY_SUBCLASS) {
            class_only = names[i].name;
        }
    }
    return class_only != NULL ? class_only : "unknown device";
}

/* Append to `out` (with `*used` characters so far) without overflowing. */
bool pci_matches(const struct pci_match *match, const struct pci_function *f)
{
    if (match->vendor_id != PCI_VENDOR_NONE) {
        return match->vendor_id == f->vendor_id && match->device_id == f->device_id;
    }
    return match->class_code == f->class_code && match->subclass == f->subclass &&
           match->prog_if == f->prog_if;
}

static void append(char *out, size_t size, size_t *used, const char *text)
{
    for (const char *p = text; *p != '\0' && *used + 1 < size; p++) {
        out[(*used)++] = *p;
    }
    out[*used] = '\0';
}

/* `digits` lowercase hex digits of `value`, into `text`. */
static void hex(char *text, uint32_t value, unsigned int digits)
{
    static const char hex_digits[] = "0123456789abcdef";
    for (unsigned int i = 0; i < digits; i++) {
        text[i] = hex_digits[(value >> (4 * (digits - 1 - i))) & 0xf];
    }
    text[digits] = '\0';
}

void pci_describe(const struct pci_function *function, char *out, size_t size)
{
    if (out == NULL || size == 0) {
        return;
    }
    char text[5];
    size_t used = 0;
    out[0] = '\0';
    hex(text, function->bus, 2);
    append(out, size, &used, text);
    append(out, size, &used, ":");
    hex(text, function->device, 2);
    append(out, size, &used, text);
    append(out, size, &used, ".");
    hex(text, function->function, 1);
    append(out, size, &used, text);
    append(out, size, &used, " ");
    hex(text, function->vendor_id, 4);
    append(out, size, &used, text);
    append(out, size, &used, ":");
    hex(text, function->device_id, 4);
    append(out, size, &used, text);
    append(out, size, &used, " ");
    append(out, size, &used, pci_class_name(function->class_code, function->subclass));
}
