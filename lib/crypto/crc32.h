/*
 * lib/crypto/crc32.h - CRC-32 (the one in zlib, PNG and Ethernet), to check that
 * files arrive whole.
 *
 * Pure computation, also compiled into the host-side unit tests
 * (tests/unit/test_crc32.c).
 */
#ifndef AUREON_LIB_CRC32_H
#define AUREON_LIB_CRC32_H

#include <stddef.h>
#include <stdint.h>

/* Continue a CRC (start from 0) over `size` more bytes. */
uint32_t crc32_update(uint32_t crc, const void *data, size_t size);

#endif /* AUREON_LIB_CRC32_H */
