/*
 * lib/crypto/chacha20.h - The ChaCha20 block function (RFC 8439) and a
 * fast-key-erasure random generator built on it.
 *
 * The generator: each 64-byte block made with the current key gives a new
 * key (its first 32 bytes) and 32 bytes of output, so a key read out of
 * memory later reveals nothing already handed out. Seeding is the caller's
 * job (kernel/random.c); this file is pure computation, also compiled into
 * the host-side unit tests (tests/unit/test_chacha20.c).
 */
#ifndef AUREON_LIB_CHACHA20_H
#define AUREON_LIB_CHACHA20_H

#include <stddef.h>
#include <stdint.h>

#define CHACHA20_KEY_SIZE   32
#define CHACHA20_NONCE_SIZE 12
#define CHACHA20_BLOCK_SIZE 64

/* One block of key stream: RFC 8439 section 2.3. */
void chacha20_block(const uint8_t key[CHACHA20_KEY_SIZE], uint32_t counter,
                    const uint8_t nonce[CHACHA20_NONCE_SIZE], uint8_t out[CHACHA20_BLOCK_SIZE]);

struct chacha20_rng {
    uint8_t key[CHACHA20_KEY_SIZE];
    uint8_t buffer[CHACHA20_BLOCK_SIZE - CHACHA20_KEY_SIZE]; /* output not yet handed out */
    size_t left;                                             /* bytes at the end of buffer */
};

/* Start from a 32-byte seed; anything buffered is dropped. */
void chacha20_rng_seed(struct chacha20_rng *rng, const uint8_t seed[CHACHA20_KEY_SIZE]);

/* `size` bytes of output; each byte is erased from the state as it is
 * handed out. */
void chacha20_rng_bytes(struct chacha20_rng *rng, void *out, size_t size);

#endif /* AUREON_LIB_CHACHA20_H */
