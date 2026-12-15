/*
 * lib/string.h - Freestanding memory primitives.
 *
 * The kernel is built with -ffreestanding and links no C library, yet GCC and
 * Clang are still allowed to emit calls to memcpy, memset, memmove and memcmp
 * (for example for struct assignment or large zero-initialisation). These four
 * are therefore a compiler runtime requirement, not a convenience, and must
 * keep their standard names and semantics.
 */
#ifndef AUREON_LIB_STRING_H
#define AUREON_LIB_STRING_H

#include <stddef.h>

/* Copy n bytes from src to dest. The regions must not overlap. Returns dest. */
void *memcpy(void *restrict dest, const void *restrict src, size_t n);

/* Fill n bytes at dest with (unsigned char)value. Returns dest. */
void *memset(void *dest, int value, size_t n);

/* Copy n bytes from src to dest; the regions may overlap. Returns dest. */
void *memmove(void *dest, const void *src, size_t n);

/*
 * Compare n bytes as unsigned char. Returns <0, 0 or >0 when a is less than,
 * equal to, or greater than b at the first differing byte.
 */
int memcmp(const void *a, const void *b, size_t n);

/* String helpers with the standard names and semantics, for kernel code. */

/* Length of the NUL-terminated string s, not counting the NUL. */
size_t strlen(const char *s);

/* Compare two NUL-terminated strings as unsigned char, like memcmp. */
int strcmp(const char *a, const char *b);

#endif /* AUREON_LIB_STRING_H */
