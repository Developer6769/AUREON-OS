/*
 * arch/x86_64/cpuid.h - The CPUID instruction.
 */
#ifndef AUREON_ARCH_X86_64_CPUID_H
#define AUREON_ARCH_X86_64_CPUID_H

#include <stdint.h>

struct cpuid_result {
    uint32_t eax, ebx, ecx, edx;
};

static inline struct cpuid_result cpuid(uint32_t leaf)
{
    struct cpuid_result r;
    __asm__ volatile("cpuid"
                     : "=a"(r.eax), "=b"(r.ebx), "=c"(r.ecx), "=d"(r.edx)
                     : "a"(leaf), "c"(0));
    return r;
}

#endif /* AUREON_ARCH_X86_64_CPUID_H */
