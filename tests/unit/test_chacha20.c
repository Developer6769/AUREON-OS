/*
 * tests/unit/test_chacha20.c - Host tests for lib/crypto/chacha20.c: the RFC 8439
 * block-function test vectors, and the generator's key erasure.
 */
#include "lib/crypto/chacha20.h"

#include "unit_test.h"

#include <string.h>

static void check_block(const uint8_t key[32], uint32_t counter, const uint8_t nonce[12],
                        const uint8_t expected[64])
{
    uint8_t out[64];
    chacha20_block(key, counter, nonce, out);
    for (int i = 0; i < 64; i++) {
        CHECK_EQ(out[i], expected[i]);
    }
}

int main(void)
{
    /* RFC 8439 section 2.3.2. */
    uint8_t key[32];
    for (int i = 0; i < 32; i++) {
        key[i] = (uint8_t)i;
    }
    const uint8_t nonce[12] = {0, 0, 0, 0x09, 0, 0, 0, 0x4a, 0, 0, 0, 0};
    static const uint8_t block_2_3_2[64] = {
        0x10, 0xf1, 0xe7, 0xe4, 0xd1, 0x3b, 0x59, 0x15, 0x50, 0x0f, 0xdd, 0x1f, 0xa3,
        0x20, 0x71, 0xc4, 0xc7, 0xd1, 0xf4, 0xc7, 0x33, 0xc0, 0x68, 0x03, 0x04, 0x22,
        0xaa, 0x9a, 0xc3, 0xd4, 0x6c, 0x4e, 0xd2, 0x82, 0x64, 0x46, 0x07, 0x9f, 0xaa,
        0x09, 0x14, 0xc2, 0xd7, 0x05, 0xd9, 0x8b, 0x02, 0xa2, 0xb5, 0x12, 0x9c, 0xd1,
        0xde, 0x16, 0x4e, 0xb9, 0xcb, 0xd0, 0x83, 0xe8, 0xa2, 0x50, 0x3c, 0x4e};
    check_block(key, 1, nonce, block_2_3_2);

    /* RFC 8439 appendix A.1, test vector 1: all zero. */
    const uint8_t zero_key[32] = {0}, zero_nonce[12] = {0};
    static const uint8_t block_a1[64] = {
        0x76, 0xb8, 0xe0, 0xad, 0xa0, 0xf1, 0x3d, 0x90, 0x40, 0x5d, 0x6a, 0xe5, 0x53,
        0x86, 0xbd, 0x28, 0xbd, 0xd2, 0x19, 0xb8, 0xa0, 0x8d, 0xed, 0x1a, 0xa8, 0x36,
        0xef, 0xcc, 0x8b, 0x77, 0x0d, 0xc7, 0xda, 0x41, 0x59, 0x7c, 0x51, 0x57, 0x48,
        0x8d, 0x77, 0x24, 0xe0, 0x3f, 0xb8, 0xd8, 0x4a, 0x37, 0x6a, 0x43, 0xb8, 0xf4,
        0x15, 0x18, 0xa1, 0x1c, 0xc3, 0x87, 0xb6, 0x69, 0xb2, 0xee, 0x65, 0x86};
    check_block(zero_key, 0, zero_nonce, block_a1);

    /* The generator: from the zero seed, the first block's second half is
     * the output and its first half the next key. */
    struct chacha20_rng rng;
    chacha20_rng_seed(&rng, zero_key);
    uint8_t out[40];
    chacha20_rng_bytes(&rng, out, 32);
    CHECK_EQ(memcmp(out, block_a1 + 32, 32), 0);
    CHECK_EQ(memcmp(rng.key, block_a1, 32), 0);
    for (size_t i = 0; i < sizeof rng.buffer; i++) {
        CHECK_EQ(rng.buffer[i], 0); /* handed out, so erased */
    }

    /* Output in uneven pieces equals output in one piece. */
    struct chacha20_rng a, b;
    chacha20_rng_seed(&a, key);
    chacha20_rng_seed(&b, key);
    uint8_t whole[1000], pieces[1000];
    chacha20_rng_bytes(&a, whole, sizeof whole);
    for (size_t done = 0, piece = 1; done < sizeof pieces; piece = piece % 37 + 1) {
        const size_t n = sizeof pieces - done < piece ? sizeof pieces - done : piece;
        chacha20_rng_bytes(&b, pieces + done, n);
        done += n;
    }
    CHECK_EQ(memcmp(whole, pieces, sizeof whole), 0);

    /* No 32-byte output block repeats, and output is not all zero. */
    int repeats = 0, zero = 1;
    for (size_t i = 0; i + 32 <= sizeof whole; i += 32) {
        for (size_t j = i + 32; j + 32 <= sizeof whole; j += 32) {
            repeats += memcmp(whole + i, whole + j, 32) == 0;
        }
        for (size_t k = i; k < i + 32; k++) {
            zero &= whole[k] == 0;
        }
    }
    CHECK_EQ(repeats, 0);
    CHECK_EQ(zero, 0);

    UNIT_TEST_MAIN_END("chacha20");
}
