/*
 * lib/sha256.h - SHA-256 (FIPS 180-4), to check files against published
 * digests.
 *
 * Pure computation, also compiled into the host-side unit tests
 * (tests/unit/test_sha256.c).
 */
#ifndef AUREON_LIB_SHA256_H
#define AUREON_LIB_SHA256_H

#include <stddef.h>
#include <stdint.h>

#define SHA256_DIGEST_SIZE 32
#define SHA256_HEX_SIZE    65 /* 64 hex digits and a NUL */

struct sha256 {
    uint32_t state[8];
    uint64_t length; /* bytes so far */
    uint8_t block[64];
    size_t used; /* bytes in block */
};

void sha256_init(struct sha256 *s);
void sha256_update(struct sha256 *s, const void *data, size_t size);
void sha256_final(struct sha256 *s, uint8_t digest[SHA256_DIGEST_SIZE]);

/* The digest of data[0 .. size) as lowercase hex. */
void sha256_hex(const void *data, size_t size, char out[SHA256_HEX_SIZE]);

#endif /* AUREON_LIB_SHA256_H */
