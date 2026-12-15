/*
 * tests/unit/test_cpuid.c - Host tests for arch/x86_64/cpuid_decode.c.
 */
#include "arch/x86_64/cpuid_decode.h"
#include "unit_test.h"

#include <string.h>

/* Four characters as CPUID returns them in one register. */
static uint32_t chars(const char *s)
{
    return (uint32_t)(uint8_t)s[0] | (uint32_t)(uint8_t)s[1] << 8 | (uint32_t)(uint8_t)s[2] << 16 |
           (uint32_t)(uint8_t)s[3] << 24;
}

static void test_vendor(void)
{
    char out[CPUID_VENDOR_SIZE];
    cpuid_vendor(chars("Genu"), chars("ineI"), chars("ntel"), out);
    CHECK_EQ(strcmp(out, "GenuineIntel"), 0);
    cpuid_vendor(chars("Auth"), chars("enti"), chars("cAMD"), out);
    CHECK_EQ(strcmp(out, "AuthenticAMD"), 0);
}

static void brand_of(const char *text48, char out[CPUID_BRAND_SIZE])
{
    char padded[48] = {0};
    memcpy(padded, text48, strlen(text48));
    uint32_t registers[12];
    for (int i = 0; i < 12; i++) {
        registers[i] = chars(padded + 4 * i);
    }
    cpuid_brand(registers, out);
}

static void test_brand(void)
{
    char out[CPUID_BRAND_SIZE];
    brand_of("QEMU Virtual CPU version 2.5+", out);
    CHECK_EQ(strcmp(out, "QEMU Virtual CPU version 2.5+"), 0);
    brand_of("       Intel(R) Xeon(R) CPU @ 2.20GHz", out);
    CHECK_EQ(strcmp(out, "Intel(R) Xeon(R) CPU @ 2.20GHz"), 0);
    brand_of("AMD Ryzen 9 7950X 16-Core Processor            ", out);
    CHECK_EQ(strcmp(out, "AMD Ryzen 9 7950X 16-Core Processor"), 0);
    brand_of("123456789012345678901234567890123456789012345678", out); /* no NUL */
    CHECK_EQ(strlen(out), 48);
    brand_of("", out);
    CHECK_EQ(strcmp(out, ""), 0);
}

static void test_signature(void)
{
    /* qemu64: family 15, model 107, stepping 1 (extended model 6). */
    struct cpuid_signature s = cpuid_decode_signature(0x00060fb1);
    CHECK_EQ(s.family, 15);
    CHECK_EQ(s.model, 0x6b);
    CHECK_EQ(s.stepping, 1);
    /* An AMD Zen 4: family 0x19 = 15 + extended 0x0a, model 0x61. */
    s = cpuid_decode_signature(0x00a60f12);
    CHECK_EQ(s.family, 0x19);
    CHECK_EQ(s.model, 0x61);
    CHECK_EQ(s.stepping, 2);
    /* Intel family 6: the extended model counts, the extended family not. */
    s = cpuid_decode_signature(0x000906ea);
    CHECK_EQ(s.family, 6);
    CHECK_EQ(s.model, 0x9e);
    CHECK_EQ(s.stepping, 0xa);
    /* Other families ignore both extended fields. */
    s = cpuid_decode_signature(0x0ff70543);
    CHECK_EQ(s.family, 5);
    CHECK_EQ(s.model, 4);
    CHECK_EQ(s.stepping, 3);
}

static void test_features(void)
{
    char out[128];
    cpuid_features(0, 0, out, sizeof out);
    CHECK_EQ(strcmp(out, ""), 0);
    cpuid_features(1u << 0 | 1u << 4 | 1u << 25 | 1u << 26, 1u << 0 | 1u << 31, out, sizeof out);
    CHECK_EQ(strcmp(out, "fpu tsc sse sse2 sse3 hypervisor"), 0);
    cpuid_features(0xffffffff, 0xffffffff, out, sizeof out);
    CHECK_EQ(strcmp(out, "fpu tsc msr pae apic mmx sse sse2 sse3 ssse3 sse4.1 sse4.2 x2apic "
                         "popcnt aes avx hypervisor"),
             0);
    /* Too small: only whole names, terminated, never past `size`. */
    char small[10];
    memset(small, 'x', sizeof small);
    cpuid_features(0xffffffff, 0, small, 9);
    CHECK_EQ(strcmp(small, "fpu tsc"), 0);
    CHECK_EQ(small[9], 'x');
    cpuid_features(1, 0, small, 1);
    CHECK_EQ(small[0], '\0');
    cpuid_features(1, 0, NULL, 4); /* ignored */
}

int main(void)
{
    test_vendor();
    test_brand();
    test_signature();
    test_features();
    UNIT_TEST_MAIN_END("cpuid");
}
