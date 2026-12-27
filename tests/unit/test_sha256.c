/*
 * tests/unit/test_sha256.c - Host tests for lib/crypto/sha256.c, with the FIPS
 * 180-4 examples and NIST's test vectors.
 */
#include "lib/crypto/sha256.h"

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
    /* PBKDF2, against Python's hashlib; a key longer than a block too. */
    static const uint8_t derived0[] = {0x12, 0x0f, 0xb6, 0xcf, 0xfc, 0xf8, 0xb3, 0x2c,
                                       0x43, 0xe7, 0x22, 0x52, 0x56, 0xc4, 0xf8, 0x37,
                                       0xa8, 0x65, 0x48, 0xc9, 0x2c, 0xcc, 0x35, 0x48,
                                       0x08, 0x05, 0x98, 0x7c, 0xb7, 0x0b, 0xe1, 0x7b};
    sha256_pbkdf2("password", "salt", 4, 1, digest);
    CHECK_EQ(memcmp(digest, derived0, sizeof derived0), 0);
    static const uint8_t derived1[] = {0xc5, 0xe4, 0x78, 0xd5, 0x92, 0x88, 0xc8, 0x41,
                                       0xaa, 0x53, 0x0d, 0xb6, 0x84, 0x5c, 0x4c, 0x8d,
                                       0x96, 0x28, 0x93, 0xa0, 0x01, 0xce, 0x4e, 0x11,
                                       0xa4, 0x96, 0x38, 0x73, 0xaa, 0x98, 0x13, 0x4a};
    sha256_pbkdf2("password", "salt", 4, 4096, digest);
    CHECK_EQ(memcmp(digest, derived1, sizeof derived1), 0);
    static const uint8_t derived2[] = {0x37, 0xc4, 0x6b, 0x98, 0xc5, 0x11, 0xdd, 0x42,
                                       0xf1, 0x74, 0x1e, 0x7d, 0x27, 0xcd, 0x1c, 0xed,
                                       0xab, 0xae, 0xc1, 0xf2, 0x30, 0xf8, 0x00, 0xd8,
                                       0x5d, 0x19, 0x25, 0x01, 0x49, 0x35, 0x88, 0x68};
    sha256_pbkdf2("xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx",
                  "0123456789abcdef", 16, 3, digest);
    CHECK_EQ(memcmp(digest, derived2, sizeof derived2), 0);
    UNIT_TEST_MAIN_END("sha256");
}
