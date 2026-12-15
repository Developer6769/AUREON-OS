/*
 * lib/string.c - Freestanding memory primitives. See lib/string.h.
 *
 * These are deliberately simple byte loops. Optimised (word-sized or
 * `rep movsb`) versions can replace them later, behind the same interface and
 * covered by the same unit tests.
 *
 * The kernel is compiled with -fno-builtin, so the compiler will not turn these
 * loops back into calls to themselves (which would recurse forever).
 */
#include "lib/string.h"

#include <stdint.h>

void *memcpy(void *restrict dest, const void *restrict src, size_t n)
{
    uint8_t *d = dest;
    const uint8_t *s = src;

    for (size_t i = 0; i < n; i++) {
        d[i] = s[i];
    }
    return dest;
}

void *memset(void *dest, int value, size_t n)
{
    uint8_t *d = dest;
    const uint8_t byte = (uint8_t)value;

    for (size_t i = 0; i < n; i++) {
        d[i] = byte;
    }
    return dest;
}

void *memmove(void *dest, const void *src, size_t n)
{
    uint8_t *d = dest;
    const uint8_t *s = src;

    if (d == s || n == 0) {
        return dest;
    }

    /*
     * Comparing unrelated pointers with < is undefined in ISO C, so compare
     * their integer values instead. When dest is below src, a forward copy
     * never overwrites unread source bytes; otherwise copy backwards.
     */
    if ((uintptr_t)d < (uintptr_t)s) {
        for (size_t i = 0; i < n; i++) {
            d[i] = s[i];
        }
    } else {
        for (size_t i = n; i > 0; i--) {
            d[i - 1] = s[i - 1];
        }
    }
    return dest;
}

int memcmp(const void *a, const void *b, size_t n)
{
    const uint8_t *pa = a;
    const uint8_t *pb = b;

    for (size_t i = 0; i < n; i++) {
        if (pa[i] != pb[i]) {
            return (int)pa[i] - (int)pb[i];
        }
    }
    return 0;
}

size_t strlen(const char *s)
{
    size_t length = 0;
    while (s[length] != '\0') {
        length++;
    }
    return length;
}

int strcmp(const char *a, const char *b)
{
    const unsigned char *x = (const unsigned char *)a;
    const unsigned char *y = (const unsigned char *)b;
    while (*x != '\0' && *x == *y) {
        x++;
        y++;
    }
    return (int)*x - (int)*y;
}
