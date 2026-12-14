/*
 * lib/format.c - Number-to-text conversion without a C library.
 * See lib/format.h.
 */
#include "lib/format.h"

#define HEX_PREFIX_LENGTH  2  /* "0x" */
#define HEX_MAX_DIGITS     16 /* 64 bits / 4 bits per digit */
#define BITS_PER_HEX_DIGIT 4

size_t format_hex_u64(char *out, size_t out_size, uint64_t value, unsigned int min_digits)
{
    static const char digit_chars[] = "0123456789abcdef";

    if (min_digits == 0) {
        min_digits = 1;
    } else if (min_digits > HEX_MAX_DIGITS) {
        min_digits = HEX_MAX_DIGITS;
    }

    /* Count significant digits: at least one, so that 0 prints as "0x0". */
    unsigned int digits = 1;
    for (uint64_t rest = value >> BITS_PER_HEX_DIGIT; rest != 0; rest >>= BITS_PER_HEX_DIGIT) {
        digits++;
    }
    if (digits < min_digits) {
        digits = min_digits;
    }

    const size_t length = HEX_PREFIX_LENGTH + digits;
    if (out == NULL) {
        return 0;
    }
    if (out_size < length + 1) {
        if (out_size > 0) {
            out[0] = '\0';
        }
        return 0;
    }

    out[0] = '0';
    out[1] = 'x';
    for (unsigned int i = 0; i < digits; i++) {
        const unsigned int shift = (digits - 1 - i) * BITS_PER_HEX_DIGIT;
        out[HEX_PREFIX_LENGTH + i] = digit_chars[(value >> shift) & 0xF];
    }
    out[length] = '\0';
    return length;
}

size_t format_dec_u64(char *out, size_t out_size, uint64_t value)
{
    /* Count digits: at least one, so that 0 prints as "0". */
    size_t length = 1;
    for (uint64_t rest = value / 10; rest != 0; rest /= 10) {
        length++;
    }

    if (out == NULL) {
        return 0;
    }
    if (out_size < length + 1) {
        if (out_size > 0) {
            out[0] = '\0';
        }
        return 0;
    }

    out[length] = '\0';
    for (size_t i = length; i > 0; i--) {
        out[i - 1] = (char)('0' + value % 10);
        value /= 10;
    }
    return length;
}
