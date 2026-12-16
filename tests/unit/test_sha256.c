/*
 * tests/unit/test_sha256.c - Host tests for lib/sha256.c, with the FIPS
 * 180-4 examples and NIST's test vectors.
 */
#include "lib/sha256.h"

#include "unit_test.h"

#include <string.h>

static void check(const char *text, const char *expected)
{
    char hex[SHA256_HEX_SIZE];
    sha256_hex(text, strlen(text), hex);
    CHECK_EQ(strcmp(hex, expected), 0);
}

int main(void)
{
    check("", "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    check("abc", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    check("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
          "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    check("The quick brown fox jumps over the lazy dog",
          "d7a8fbb307d7809469ca9abcb0082e4f8d5651e46d3cdb762d02d0bf37c9e592");
    /* 55, 56 and 64 bytes: the padding's edge cases. */
    check("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
          "9f4390f8d30c2dd92ec9f095b65e2b9ae9b0a925a5258e241c9f1e910f734318");
    check("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
          "b35439a4ac6f0948b6d6f9e3c6af0f5f590ce20f1bde7090ef7970686ec6738a");
    check("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
          "ffe054fe7ae0cb6dc65c3af9b61d5209f439851db43d0ba5997337df154668eb");

    /* A million 'a's, fed in uneven pieces. */
    static char block[1000];
    memset(block, 'a', sizeof block);
    struct sha256 s;
    sha256_init(&s);
    for (size_t done = 0, piece = 1; done < 1000000; piece = piece % 997 + 1) {
        const size_t n = 1000000 - done < piece ? 1000000 - done : piece;
        sha256_update(&s, block, n);
        done += n;
    }
    uint8_t digest[SHA256_DIGEST_SIZE];
    sha256_final(&s, digest);
    static const uint8_t million[SHA256_DIGEST_SIZE] = {
        0xcd, 0xc7, 0x6e, 0x5c, 0x99, 0x14, 0xfb, 0x92, 0x81, 0xa1, 0xc7,
        0xe2, 0x84, 0xd7, 0x3e, 0x67, 0xf1, 0x80, 0x9a, 0x48, 0xa4, 0x97,
        0x20, 0x0e, 0x04, 0x6d, 0x39, 0xcc, 0xc7, 0x11, 0x2c, 0xd0};
    CHECK_EQ(memcmp(digest, million, sizeof million), 0);
    UNIT_TEST_MAIN_END("sha256");
}
