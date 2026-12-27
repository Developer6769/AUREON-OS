/*
 * tests/unit/test_crc32.c - Host tests for lib/crypto/crc32.c.
 */
#include "lib/crypto/crc32.h"

#include "unit_test.h"

#include <string.h>

/* Bit by bit, straight from the definition. */
static uint32_t reference(const uint8_t *p, size_t n)
{
    uint32_t crc = 0xffffffffu;
    for (size_t i = 0; i < n; i++) {
        crc ^= p[i];
        for (int k = 0; k < 8; k++) {
            crc = (crc & 1) != 0 ? (crc >> 1) ^ 0xedb88320u : crc >> 1;
        }
    }
    return ~crc;
}

int main(void)
{
    CHECK_EQ(crc32_update(0, "123456789", 9), 0xcbf43926u); /* the standard check value */
    CHECK_EQ(crc32_update(0, "", 0), 0);
    CHECK_EQ(crc32_update(0, "The quick brown fox jumps over the lazy dog", 43), 0x414fa339u);
    static uint8_t data[5000];
    for (size_t i = 0; i < sizeof data; i++) {
        data[i] = (uint8_t)(i * 131 + (i >> 5));
    }
    for (size_t n = 0; n < sizeof data; n += 97) {
        CHECK_EQ(crc32_update(0, data, n), reference(data, n));
    }
    /* In pieces, the same as all at once. */
    CHECK_EQ(crc32_update(crc32_update(0, data, 1234), data + 1234, 3766),
             crc32_update(0, data, 5000));
    UNIT_TEST_MAIN_END("crc32");
}
