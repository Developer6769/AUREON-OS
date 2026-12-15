/*
 * tests/unit/test_pci.c - Host tests for drivers/pci/pci_config.h and
 * drivers/pci/pci_class.c.
 */
#include "drivers/pci/pci_config.h"
#include "unit_test.h"

#include <string.h>

static void test_config_address(void)
{
    CHECK_EQ(pci_config_address(0, 0, 0, 0), 0x80000000u);
    CHECK_EQ(pci_config_address(0, 31, 0, 0), 0x8000f800u);
    CHECK_EQ(pci_config_address(0, 0, 7, 0), 0x80000700u);
    CHECK_EQ(pci_config_address(255, 0, 0, 0), 0x80ff0000u);
    CHECK_EQ(pci_config_address(0, 0, 0, 0xfc), 0x800000fcu);
    /* The low two offset bits are not part of the address. */
    CHECK_EQ(pci_config_address(0, 0, 0, 0x0f), 0x8000000cu);
    /* Out-of-range device and function numbers stay in their fields. */
    CHECK_EQ(pci_config_address(0, 32, 0, 0), 0x80000000u);
    CHECK_EQ(pci_config_address(0, 0, 8, 0), 0x80000000u);
    /* Every field combination is distinct, and the enable bit is set. */
    for (unsigned int bus = 0; bus < 256; bus += 51) {
        for (unsigned int device = 0; device < 32; device++) {
            for (unsigned int function = 0; function < 8; function++) {
                const uint32_t a =
                    pci_config_address((uint8_t)bus, (uint8_t)device, (uint8_t)function, 0x08);
                CHECK_EQ(a >> 31, 1);
                CHECK_EQ((a >> 16) & 0xff, bus);
                CHECK_EQ((a >> 11) & 0x1f, device);
                CHECK_EQ((a >> 8) & 0x7, function);
                CHECK_EQ(a & 0xff, 0x08);
            }
        }
    }
}

static void check_name(uint8_t class_code, uint8_t subclass, const char *expected)
{
    const char *name = pci_class_name(class_code, subclass);
    if (strcmp(name, expected) != 0) {
        fprintf(stderr, "    class %02x:%02x is \"%s\", expected \"%s\"\n", class_code, subclass,
                name, expected);
    }
    CHECK_EQ(strcmp(name, expected), 0);
}

static void test_class_names(void)
{
    /* The devices of QEMU's q35 machine. */
    check_name(0x06, 0x00, "host bridge");
    check_name(0x03, 0x00, "VGA controller");
    check_name(0x02, 0x00, "Ethernet controller");
    check_name(0x06, 0x01, "ISA bridge");
    check_name(0x01, 0x06, "SATA controller");
    check_name(0x0c, 0x05, "SMBus controller");
    /* An unknown subclass falls back to its class; an unknown class too. */
    check_name(0x01, 0x80, "storage controller");
    check_name(0x06, 0x80, "bridge");
    check_name(0x0c, 0x03, "USB controller");
    check_name(0x11, 0x00, "unknown device");
    check_name(0xff, 0xff, "unknown device");
    /* Every pair has a name. */
    for (unsigned int c = 0; c < 256; c++) {
        for (unsigned int s = 0; s < 256; s++) {
            const char *name = pci_class_name((uint8_t)c, (uint8_t)s);
            CHECK_EQ(name != NULL && name[0] != '\0', 1);
        }
    }
}

int main(void)
{
    test_config_address();
    test_class_names();
    UNIT_TEST_MAIN_END("pci");
}
