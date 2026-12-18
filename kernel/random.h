/*
 * kernel/random.h - Unpredictable numbers for network identifiers.
 *
 * TCP initial sequence numbers, DNS query ids and source ports, DHCP
 * transaction ids and TCP's local ports must not be guessable by another
 * host, or it can forge answers and inject into connections. Where the
 * processor has RDRAND, every number mixes in its output. Without it, the
 * numbers come from the time-stamp counter, sampled at boot and at each
 * call and stirred into one state: hard to predict from the network, but
 * not cryptographic. The boot log says which is in use.
 */
#ifndef AUREON_KERNEL_RANDOM_H
#define AUREON_KERNEL_RANDOM_H

#include <stdbool.h>
#include <stdint.h>

/* Seed the state and detect RDRAND, logging the result. Calls before
 * this one seed it themselves, without the log line. */
void random_init(void);

/* Whether RDRAND is in use. */
bool random_hardware(void);

uint64_t random_u64(void);
uint32_t random_u32(void);

/* A number in [0, bound); bound must not be 0. */
uint32_t random_below(uint32_t bound);

#endif /* AUREON_KERNEL_RANDOM_H */
