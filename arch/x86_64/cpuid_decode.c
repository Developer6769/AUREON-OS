/*
 * arch/x86_64/cpuid_decode.c - Turning CPUID results into text.
 * See cpuid_decode.h.
 */
#include "arch/x86_64/cpuid_decode.h"

#include <stddef.h>
#include <stdint.h>

static void put_register(char *out, uint32_t value)
{
    for (int i = 0; i < 4; i++) {
        out[i] = (char)(value >> (8 * i));
    }
}

void cpuid_vendor(uint32_t ebx, uint32_t edx, uint32_t ecx, char out[CPUID_VENDOR_SIZE])
{
    put_register(out, ebx);
    put_register(out + 4, edx);
    put_register(out + 8, ecx);
    out[12] = '\0';
}

void cpuid_brand(const uint32_t registers[12], char out[CPUID_BRAND_SIZE])
{
    char raw[CPUID_BRAND_SIZE];
    for (int i = 0; i < 12; i++) {
        put_register(raw + 4 * i, registers[i]);
    }
    raw[48] = '\0';
    size_t start = 0;
    while (raw[start] == ' ') {
        start++;
    }
    size_t length = 0;
    while (raw[start + length] != '\0') {
        out[length] = raw[start + length];
        length++;
    }
    while (length > 0 && out[length - 1] == ' ') {
        length--;
    }
    out[length] = '\0';
}

struct cpuid_signature cpuid_decode_signature(uint32_t eax)
{
    const unsigned int stepping = eax & 0xf;
    const unsigned int base_model = (eax >> 4) & 0xf;
    const unsigned int base_family = (eax >> 8) & 0xf;
    const unsigned int extended_model = (eax >> 16) & 0xf;
    const unsigned int extended_family = (eax >> 20) & 0xff;
    struct cpuid_signature signature = {base_family, base_model, stepping};
    if (base_family == 15) {
        signature.family += extended_family;
    }
    if (base_family == 6 || base_family == 15) {
        signature.model += extended_model << 4;
    }
    return signature;
}

struct feature {
    const char *name;
    uint8_t in_ecx; /* 0: the bit is in EDX */
    uint8_t bit;
};

static const struct feature features[] = {
    {"fpu", 0, 0},     {"tsc", 0, 4},         {"msr", 0, 5},     {"pae", 0, 6},     {"apic", 0, 9},
    {"mmx", 0, 23},    {"sse", 0, 25},        {"sse2", 0, 26},   {"sse3", 1, 0},    {"ssse3", 1, 9},
    {"sse4.1", 1, 19}, {"sse4.2", 1, 20},     {"x2apic", 1, 21}, {"popcnt", 1, 23}, {"aes", 1, 25},
    {"avx", 1, 28},    {"hypervisor", 1, 31},
};

void cpuid_features(uint32_t edx, uint32_t ecx, char *out, size_t size)
{
    if (out == NULL || size == 0) {
        return;
    }
    size_t used = 0;
    out[0] = '\0';
    for (size_t i = 0; i < sizeof features / sizeof features[0]; i++) {
        const uint32_t reg = features[i].in_ecx ? ecx : edx;
        if ((reg >> features[i].bit & 1) == 0) {
            continue;
        }
        size_t length = 0;
        while (features[i].name[length] != '\0') {
            length++;
        }
        const size_t needed = (used > 0 ? 1 : 0) + length;
        if (used + needed + 1 > size) {
            return; /* only whole names */
        }
        if (used > 0) {
            out[used++] = ' ';
        }
        for (size_t j = 0; j < length; j++) {
            out[used++] = features[i].name[j];
        }
        out[used] = '\0';
    }
}
