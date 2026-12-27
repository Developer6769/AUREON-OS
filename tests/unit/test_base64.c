/*
 * tests/unit/test_base64.c - Host tests for lib/crypto/base64.c, with RFC 4648's
 * test vectors.
 */
#include "lib/crypto/base64.h"

#include "unit_test.h"

#include <stdint.h>
#include <string.h>

static void round_trip(const char *plain, const char *encoded)
{
    char out[64];
    const size_t n = base64_encoded_size(strlen(plain));
    CHECK_EQ(n, strlen(encoded));
    base64_encode(plain, strlen(plain), out);
    CHECK_EQ(memcmp(out, encoded, n), 0);
    uint8_t back[64];
    size_t written;
    CHECK_EQ(base64_decode(encoded, strlen(encoded), back, &written), true);
    CHECK_EQ(written, strlen(plain));
    CHECK_EQ(memcmp(back, plain, written), 0);
}

static bool decodes(const char *text)
{
    uint8_t out[64];
    size_t written;
    return base64_decode(text, strlen(text), out, &written);
}

int main(void)
{
    round_trip("", "");
    round_trip("f", "Zg==");
    round_trip("fo", "Zm8=");
    round_trip("foo", "Zm9v");
    round_trip("foob", "Zm9vYg==");
    round_trip("fooba", "Zm9vYmE=");
    round_trip("foobar", "Zm9vYmFy");

    /* Every byte value, both ways. */
    static uint8_t all[256];
    for (int i = 0; i < 256; i++) {
        all[i] = (uint8_t)i;
    }
    static char text[400];
    base64_encode(all, 256, text);
    CHECK_EQ(memcmp(text, "AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8g", 44), 0);
    CHECK_EQ(memcmp(text + base64_encoded_size(256) - 4, "/P3+/w==", 8) == 0 ||
                 memcmp(text + base64_encoded_size(256) - 4, "/w==", 4) == 0,
             1);
    static uint8_t back[300];
    size_t written;
    CHECK_EQ(base64_decode(text, base64_encoded_size(256), back, &written), true);
    CHECK_EQ(written, 256);
    CHECK_EQ(memcmp(back, all, 256), 0);

    /* Whitespace is skipped; anything else is an error. */
    CHECK_EQ(decodes("Zm9v\nYmFy\n"), true);
    CHECK_EQ(decodes(" Zm 9v "), true);
    CHECK_EQ(decodes("Zm9v!"), false);
    CHECK_EQ(decodes("Zm9"), false);      /* cut short */
    CHECK_EQ(decodes("Z==="), false);     /* padding too early */
    CHECK_EQ(decodes("Zg==Zg=="), false); /* data after padding */
    CHECK_EQ(decodes("Zg=a"), false);
    CHECK_EQ(decodes("Zg==\n"), true);
    UNIT_TEST_MAIN_END("base64");
}
