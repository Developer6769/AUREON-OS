/*
 * kernel/random.h - The kernel's random numbers.
 *
 * One generator for everything that must not be guessed: TCP initial
 * sequence numbers and local ports, DNS ids and ports, DHCP transaction
 * ids, the stack canary, ASLR offsets and /dev/random. It is ChaCha20 with
 * fast key erasure (lib/chacha20.c), seeded by SHA-256 over RDRAND output
 * and time-stamp counter samples, and reseeded the same way every
 * RESEED_INTERVAL calls. Without RDRAND only the TSC samples seed it: hard
 * to predict from the network, but not cryptographic. The boot log says
 * which is in use.
 */
#ifndef AUREON_KERNEL_RANDOM_H
#define AUREON_KERNEL_RANDOM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Seed the state and detect RDRAND, logging the result. Calls before
 * this one seed it themselves, without the log line. */
void random_init(void);

/* Whether RDRAND is in use. */
bool random_hardware(void);

/* `size` random bytes. Runs with interrupts off: keep `size` small. */
void random_bytes(void *out, size_t size);

uint64_t random_u64(void);
uint32_t random_u32(void);

/* A number in [0, bound); bound must not be 0. */
uint32_t random_below(uint32_t bound);

#endif /* AUREON_KERNEL_RANDOM_H */
