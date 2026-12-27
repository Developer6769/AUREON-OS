/*
 * lib/crypto/base64.h - Base64 (RFC 4648), for moving binary files as text.
 *
 * Pure computation, also compiled into the host-side unit tests
 * (tests/unit/test_base64.c).
 */
#ifndef AUREON_LIB_BASE64_H
#define AUREON_LIB_BASE64_H

#include <stdbool.h>
#include <stddef.h>

/* Characters base64_encode() writes for `size` bytes (no NUL). */
size_t base64_encoded_size(size_t size);

/* Encode data[0 .. size) into `out` (base64_encoded_size(size) bytes). */
void base64_encode(const void *data, size_t size, char *out);

/*
 * Decode `size` characters of `text` into `out` (room for size / 4 * 3 + 3
 * bytes), skipping whitespace. False on any other character outside the
 * alphabet, or padding in the wrong place; *written is the bytes decoded.
 */
bool base64_decode(const char *text, size_t size, void *out, size_t *written);

#endif /* AUREON_LIB_BASE64_H */
