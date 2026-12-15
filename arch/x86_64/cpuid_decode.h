/*
 * arch/x86_64/cpuid_decode.h - Turning CPUID results into text.
 *
 * Pure computation, also compiled into the host-side unit tests
 * (tests/unit/test_cpuid.c). arch/x86_64/cpuid.c runs the instruction.
 */
#ifndef AUREON_ARCH_X86_64_CPUID_DECODE_H
#define AUREON_ARCH_X86_64_CPUID_DECODE_H

#include <stddef.h>
#include <stdint.h>

/* Leaf 0 gives the vendor in EBX, EDX, ECX, in that order: 12 characters. */
#define CPUID_VENDOR_SIZE 13
void cpuid_vendor(uint32_t ebx, uint32_t edx, uint32_t ecx, char out[CPUID_VENDOR_SIZE]);

/* Leaves 0x80000002-4 give the brand string in EAX, EBX, ECX, EDX each: 48
 * characters, NUL-padded, often with leading spaces, which are dropped. */
#define CPUID_BRAND_SIZE 49
void cpuid_brand(const uint32_t registers[12], char out[CPUID_BRAND_SIZE]);

struct cpuid_signature {
    unsigned int family, model, stepping;
};

/* Leaf 1's EAX. The extended family is added for family 15; the extended
 * model is prepended for families 6 and 15. */
struct cpuid_signature cpuid_decode_signature(uint32_t eax);

/*
 * Leaf 1's EDX and ECX: the names of a few well-known features that are
 * present, space-separated, such as "fpu tsc apic sse sse2". Writes at most
 * `size` bytes, NUL included.
 */
void cpuid_features(uint32_t edx, uint32_t ecx, char *out, size_t size);

#endif /* AUREON_ARCH_X86_64_CPUID_DECODE_H */
