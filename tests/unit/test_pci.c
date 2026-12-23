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

static void test_describe(void)
{
    const struct pci_function sata = {.bus = 0,
                                      .device = 0x1f,
                                      .function = 2,
                                      .vendor_id = 0x8086,
                                      .device_id = 0x2922,
                                      .class_code = 0x01,
                                      .subclass = 0x06};
    char out[PCI_DESCRIPTION_SIZE];
    pci_describe(&sata, out, sizeof out);
    CHECK_EQ(strcmp(out, "00:1f.2 8086:2922 SATA controller"), 0);

    const struct pci_function high = {.bus = 0xab,
                                      .device = 0x0c,
                                      .function = 7,
                                      .vendor_id = 0xfeed,
                                      .device_id = 0x0001,
                                      .class_code = 0x99,
                                      .subclass = 0x00};
    pci_describe(&high, out, sizeof out);
    CHECK_EQ(strcmp(out, "ab:0c.7 feed:0001 unknown device"), 0);

    /* Too small: truncated, still terminated, never past `size`. */
    char small[9];
    memset(small, 'x', sizeof small);
    pci_describe(&sata, small, 8);
    CHECK_EQ(strcmp(small, "00:1f.2"), 0);
    CHECK_EQ(small[8], 'x');
    pci_describe(&sata, small, 1);
    CHECK_EQ(small[0], '\0');
    pci_describe(&sata, NULL, 10); /* ignored */

    /* The longest name fits in PCI_DESCRIPTION_SIZE. */
    for (unsigned int c = 0; c < 256; c++) {
        for (unsigned int s = 0; s < 256; s++) {
            const struct pci_function f = {.bus = 0xff,
                                           .device = 0x1f,
                                           .function = 7,
                                           .vendor_id = 0xffff,
                                           .device_id = 0xffff,
                                           .class_code = (uint8_t)c,
                                           .subclass = (uint8_t)s};
            char big[128];
            pci_describe(&f, big, sizeof big);
            CHECK_EQ(strlen(big) < PCI_DESCRIPTION_SIZE, 1);
        }
    }
}

static void test_matches(void)
{
    const struct pci_function f = {
        .vendor_id = 0x8086, .device_id = 0x2922, .class_code = 1, .subclass = 6, .prog_if = 1};
    const struct pci_match yes[] = {PCI_MATCH_DEVICE(0x8086, 0x2922), PCI_MATCH_CLASS(1, 6, 1)};
    const struct pci_match no[] = {PCI_MATCH_DEVICE(0x8086, 0x2923),
                                   PCI_MATCH_DEVICE(0x1af4, 0x2922), PCI_MATCH_CLASS(2, 6, 1),
                                   PCI_MATCH_CLASS(1, 8, 1), PCI_MATCH_CLASS(1, 6, 0)};
    for (size_t i = 0; i < sizeof yes / sizeof yes[0]; i++) {
        CHECK_EQ(pci_matches(&yes[i], &f), 1);
    }
    for (size_t i = 0; i < sizeof no / sizeof no[0]; i++) {
        CHECK_EQ(pci_matches(&no[i], &f), 0);
    }
}

int main(void)
{
    test_matches();
    test_config_address();
    test_class_names();
    test_describe();
    UNIT_TEST_MAIN_END("pci");
}
