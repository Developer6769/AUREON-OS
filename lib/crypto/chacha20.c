/*
 * lib/crypto/chacha20.c - ChaCha20 (RFC 8439) and a generator built on it. See
 * chacha20.h.
 */
#include "lib/crypto/chacha20.h"

#include <stddef.h>
#include <stdint.h>

static uint32_t load32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void store32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint32_t rotl(uint32_t v, int n)
{
    return v << n | v >> (32 - n);
}

#define QUARTER(a, b, c, d)                                                                        \
    do {                                                                                           \
        a += b;                                                                                    \
        d = rotl(d ^ a, 16);                                                                       \
        c += d;                                                                                    \
        b = rotl(b ^ c, 12);                                                                       \
        a += b;                                                                                    \
        d = rotl(d ^ a, 8);                                                                        \
        c += d;                                                                                    \
        b = rotl(b ^ c, 7);                                                                        \
    } while (0)

void chacha20_block(const uint8_t key[CHACHA20_KEY_SIZE], uint32_t counter,
                    const uint8_t nonce[CHACHA20_NONCE_SIZE], uint8_t out[CHACHA20_BLOCK_SIZE])
{
    uint32_t in[16] = {0x61707865, 0x3320646e, 0x79622d32, 0x6b206574};
    for (int i = 0; i < 8; i++) {
        in[4 + i] = load32(key + 4 * i);
    }
    in[12] = counter;
    for (int i = 0; i < 3; i++) {
        in[13 + i] = load32(nonce + 4 * i);
    }
    uint32_t x[16];
    for (int i = 0; i < 16; i++) {
        x[i] = in[i];
    }
    for (int round = 0; round < 10; round++) {
        QUARTER(x[0], x[4], x[8], x[12]);
        QUARTER(x[1], x[5], x[9], x[13]);
        QUARTER(x[2], x[6], x[10], x[14]);
        QUARTER(x[3], x[7], x[11], x[15]);
        QUARTER(x[0], x[5], x[10], x[15]);
        QUARTER(x[1], x[6], x[11], x[12]);
        QUARTER(x[2], x[7], x[8], x[13]);
        QUARTER(x[3], x[4], x[9], x[14]);
    }
    for (int i = 0; i < 16; i++) {
        store32(out + 4 * i, x[i] + in[i]);
    }
}

void chacha20_rng_seed(struct chacha20_rng *rng, const uint8_t seed[CHACHA20_KEY_SIZE])
{
    for (size_t i = 0; i < CHACHA20_KEY_SIZE; i++) {
        rng->key[i] = seed[i];
    }
    for (size_t i = 0; i < sizeof rng->buffer; i++) {
        rng->buffer[i] = 0;
    }
    rng->left = 0;
}

void chacha20_rng_bytes(struct chacha20_rng *rng, void *out, size_t size)
{
    static const uint8_t nonce[CHACHA20_NONCE_SIZE] = {0};
    uint8_t *to = out;
    while (size > 0) {
        if (rng->left == 0) {
            /* A fresh key every block: the old one is overwritten here. */
            uint8_t block[CHACHA20_BLOCK_SIZE];
            chacha20_block(rng->key, 0, nonce, block);
            for (size_t i = 0; i < CHACHA20_KEY_SIZE; i++) {
                rng->key[i] = block[i];
            }
            for (size_t i = 0; i < sizeof rng->buffer; i++) {
                rng->buffer[i] = block[CHACHA20_KEY_SIZE + i];
            }
            for (size_t i = 0; i < sizeof block; i++) {
                ((volatile uint8_t *)block)[i] = 0;
            }
            rng->left = sizeof rng->buffer;
        }
        const size_t at = sizeof rng->buffer - rng->left;
        *to++ = rng->buffer[at];
        rng->buffer[at] = 0;
        rng->left--;
        size--;
    }
}
