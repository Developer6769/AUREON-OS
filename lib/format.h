/*
 * lib/format.h - Number-to-text conversion without a C library.
 *
 * The kernel has no printf. These helpers write into caller-provided buffers,
 * never allocate, and never write past the given size. They are pure
 * functions, also compiled into the host-side unit tests.
 */
#ifndef AUREON_LIB_FORMAT_H
#define AUREON_LIB_FORMAT_H

#include <stddef.h>
#include <stdint.h>

/* Buffer size that fits any formatted uint64_t: "0x" + 16 digits + NUL. */
#define FORMAT_HEX_U64_BUFFER_SIZE 19

/*
 * Write `value` as "0x" followed by lowercase hexadecimal digits, padded with
 * leading zeros to at least `min_digits` digits (values above 16 are treated as
 * 16; 0 is treated as 1), and NUL-terminate it.
 *
 * Returns the number of characters written, excluding the NUL. If `out` is
 * NULL or `out_size` is too small for the result, nothing is formatted, `out`
 * is set to "" when possible, and 0 is returned.
 */
size_t format_hex_u64(char *out, size_t out_size, uint64_t value, unsigned int min_digits);

/* Buffer size that fits any formatted uint64_t in decimal: 20 digits + NUL. */
#define FORMAT_DEC_U64_BUFFER_SIZE 21

/*
 * Write `value` in decimal, without padding or separators, and NUL-terminate
 * it. Returns the number of characters written, excluding the NUL. Buffer
 * handling is the same as for format_hex_u64(): on a NULL `out` or a buffer
 * that is too small, nothing is formatted, `out` is set to "" when possible,
 * and 0 is returned.
 */
size_t format_dec_u64(char *out, size_t out_size, uint64_t value);

#endif /* AUREON_LIB_FORMAT_H */
