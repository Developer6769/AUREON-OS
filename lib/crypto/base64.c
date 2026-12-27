/*
 * lib/crypto/base64.c - Base64. See base64.h.
 */
#include "lib/crypto/base64.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

size_t base64_encoded_size(size_t size)
{
    return (size + 2) / 3 * 4;
}

void base64_encode(const void *data, size_t size, char *out)
{
    const uint8_t *in = data;
    size_t o = 0;
    for (size_t i = 0; i < size; i += 3) {
        const size_t left = size - i;
        const uint32_t group = (uint32_t)in[i] << 16 | (left > 1 ? (uint32_t)in[i + 1] << 8 : 0) |
                               (left > 2 ? in[i + 2] : 0);
        out[o++] = alphabet[group >> 18];
        out[o++] = alphabet[(group >> 12) & 63];
        out[o++] = left > 1 ? alphabet[(group >> 6) & 63] : '=';
        out[o++] = left > 2 ? alphabet[group & 63] : '=';
    }
}

static int value_of(char c)
{
    if (c >= 'A' && c <= 'Z') {
        return c - 'A';
    }
    if (c >= 'a' && c <= 'z') {
        return c - 'a' + 26;
    }
    if (c >= '0' && c <= '9') {
        return c - '0' + 52;
    }
    return c == '+' ? 62 : c == '/' ? 63 : -1;
}

bool base64_decode(const char *text, size_t size, void *out, size_t *written)
{
    uint8_t *bytes = out;
    size_t o = 0;
    uint32_t group = 0;
    unsigned int count = 0, padding = 0;
    *written = 0;
    for (size_t i = 0; i < size; i++) {
        const char c = text[i];
        if (c == ' ' || c == '\n' || c == '\r' || c == '\t') {
            continue;
        }
        if (c == '=') {
            /* Only in the last two places of a group. */
            if (count < 2) {
                return false;
            }
            padding++;
            group <<= 6;
            count++;
        } else {
            const int v = value_of(c);
            if (v < 0 || padding > 0) {
                return false;
            }
            group = group << 6 | (uint32_t)v;
            count++;
        }
        if (count == 4) {
            bytes[o++] = (uint8_t)(group >> 16);
            if (padding < 2) {
                bytes[o++] = (uint8_t)(group >> 8);
            }
            if (padding < 1) {
                bytes[o++] = (uint8_t)group;
            }
            group = 0;
            count = 0;
            if (padding > 0) {
                /* Nothing but whitespace may follow. */
                for (size_t k = i + 1; k < size; k++) {
                    if (text[k] != ' ' && text[k] != '\n' && text[k] != '\r' && text[k] != '\t') {
                        return false;
                    }
                }
                break;
            }
        }
    }
    *written = o;
    return count == 0;
}
