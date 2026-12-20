/*
 * kernel/random.c - The kernel's random numbers. See random.h.
 */
#include "kernel/random.h"

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/cpuid.h"
#include "arch/x86_64/spinlock.h"
#include "kernel/console.h"
#include "lib/chacha20.h"
#include "lib/sha256.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CPUID_1_ECX_RDRAND (1u << 30)
#define RDRAND_TRIES       10   /* Intel's advice for a transient underflow */
#define RDRAND_WORDS       8    /* 512 bits in at each (re)seed */
#define TSC_SAMPLES        64   /* timing jitter in at each (re)seed */
#define RESEED_INTERVAL    1024 /* calls between reseeds from RDRAND */

static struct chacha20_rng rng;
static bool seeded;
static bool hardware;
static uint32_t calls_since_reseed;
static struct spinlock random_lock = SPINLOCK_INIT("random: lock taken twice on one CPU");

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

/* The new key: SHA-256 of the old key, RDRAND output and TSC samples, so
 * a reseed never loses what earlier seeds put in. With random_lock held. */
static void reseed(void)
{
    struct sha256 s;
    sha256_init(&s);
    sha256_update(&s, rng.key, sizeof rng.key);
    for (int i = 0; hardware && i < RDRAND_WORDS; i++) {
        uint64_t value;
        if (!rdrand(&value)) {
            break; /* what was gathered stays in; the TSC samples follow */
        }
        sha256_update(&s, &value, sizeof value);
    }
    for (int i = 0; i < TSC_SAMPLES; i++) {
        const uint64_t tsc = cpu_read_tsc();
        sha256_update(&s, &tsc, sizeof tsc);
    }
    uint8_t key[SHA256_DIGEST_SIZE];
    sha256_final(&s, key);
    chacha20_rng_seed(&rng, key);
    for (size_t i = 0; i < sizeof key; i++) {
        ((volatile uint8_t *)key)[i] = 0;
    }
    for (size_t i = 0; i < sizeof s; i++) {
        ((volatile uint8_t *)&s)[i] = 0;
    }
    calls_since_reseed = 0;
}

static void seed(void)
{
    uint64_t probe;
    hardware = cpuid(0).eax >= 1 && (cpuid(1).ecx & CPUID_1_ECX_RDRAND) != 0 && rdrand(&probe);
    reseed();
    seeded = true;
}

void random_init(void)
{
    const bool enabled = spin_lock_irqsave(&random_lock);
    if (!seeded) {
        seed();
    } else {
        reseed(); /* more TSC jitter than the very first call had */
    }
    spin_unlock_irqrestore(&random_lock, enabled);
    console_write(hardware ? "[random] ChaCha20, seeded and reseeded from RDRAND\n"
                           : "[random] ChaCha20 seeded from TSC timing only "
                             "(no RDRAND: not cryptographic)\n");
}

bool random_hardware(void)
{
    return hardware;
}

void random_bytes(void *out, size_t size)
{
    const bool enabled = spin_lock_irqsave(&random_lock);
    if (!seeded) {
        seed();
    } else if (hardware && ++calls_since_reseed >= RESEED_INTERVAL) {
        reseed();
    }
    chacha20_rng_bytes(&rng, out, size);
    spin_unlock_irqrestore(&random_lock, enabled);
}

uint64_t random_u64(void)
{
    uint64_t value;
    random_bytes(&value, sizeof value);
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
