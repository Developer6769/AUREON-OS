/*
 * kernel/random.c - Unpredictable numbers for network identifiers. See
 * random.h.
 */
#include "kernel/random.h"

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/cpuid.h"
#include "arch/x86_64/spinlock.h"
#include "kernel/console.h"

#include <stdbool.h>
#include <stdint.h>

#define CPUID_1_ECX_RDRAND (1u << 30)
#define RDRAND_TRIES       10 /* Intel's advice for a transient underflow */

static uint64_t state;
static bool seeded;
static bool hardware;
static struct spinlock random_lock = SPINLOCK_INIT("random: lock taken twice on one CPU");

/* SplitMix64: steps the state and returns a well-mixed 64-bit value. */
static uint64_t splitmix(void)
{
    uint64_t z = (state += 0x9e3779b97f4a7c15ull);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
}

static bool rdrand(uint64_t *value)
{
    for (int i = 0; i < RDRAND_TRIES; i++) {
        uint8_t ok;
        __asm__ volatile("rdrand %0; setc %1" : "=r"(*value), "=qm"(ok) : : "cc");
        if (ok) {
            return true;
        }
    }
    return false;
}

static void seed(void)
{
    hardware = cpuid(0).eax >= 1 && (cpuid(1).ecx & CPUID_1_ECX_RDRAND) != 0;
    state = cpu_read_tsc();
    uint64_t value;
    if (hardware && rdrand(&value)) {
        state ^= value;
    } else {
        hardware = false;
    }
    seeded = true;
}

void random_init(void)
{
    const bool enabled = spin_lock_irqsave(&random_lock);
    seed();
    spin_unlock_irqrestore(&random_lock, enabled);
    console_write(hardware ? "[random] RDRAND in use for network identifiers\n"
                           : "[random] no RDRAND: network identifiers from TSC timing "
                             "(not cryptographic)\n");
}

bool random_hardware(void)
{
    return hardware;
}

uint64_t random_u64(void)
{
    const bool enabled = spin_lock_irqsave(&random_lock);
    if (!seeded) {
        seed();
    }
    /* Each call stirs in the time of the call. */
    const uint64_t tsc = cpu_read_tsc();
    state ^= tsc << 32 | tsc >> 32;
    uint64_t value = splitmix();
    uint64_t extra;
    if (hardware && rdrand(&extra)) {
        value ^= extra;
    }
    spin_unlock_irqrestore(&random_lock, enabled);
    return value;
}

uint32_t random_u32(void)
{
    return (uint32_t)(random_u64() >> 32);
}

uint32_t random_below(uint32_t bound)
{
    /* 64 random bits reduced mod a 32-bit bound: the bias is below 2^-32. */
    return (uint32_t)(random_u64() % bound);
}
