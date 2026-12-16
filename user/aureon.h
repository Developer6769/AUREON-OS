/*
 * user/aureon.h - What a user program needs to talk to the AUREON OS kernel:
 * the system calls of kernel/syscall.h, and a few helpers. No C library.
 *
 * A program defines int main(int argc, char **argv); crt0.c starts it and
 * passes its return value to exit().
 */
#ifndef AUREON_USER_AUREON_H
#define AUREON_USER_AUREON_H

#include <stddef.h>
#include <stdint.h>

#define SYS_EXIT     0
#define SYS_WRITE    1
#define SYS_READ_KEY 2
#define SYS_SLEEP    3
#define SYS_TIME     4
#define SYS_GETPID   5
#define SYS_YIELD    6

static inline long syscall3(long number, long a, long b, long c)
{
    long result;
    __asm__ volatile("int $0x80" : "=a"(result) : "a"(number), "D"(a), "S"(b), "d"(c) : "memory");
    return result;
}

__attribute__((noreturn)) static inline void exit(int status)
{
    syscall3(SYS_EXIT, status, 0, 0);
    __builtin_unreachable();
}

static inline long write(const void *buffer, size_t length)
{
    return syscall3(SYS_WRITE, (long)buffer, (long)length, 0);
}

static inline int read_key(void)
{
    return (int)syscall3(SYS_READ_KEY, 0, 0, 0);
}

static inline void sleep_ms(unsigned long milliseconds)
{
    syscall3(SYS_SLEEP, (long)milliseconds, 0, 0);
}

static inline unsigned long time_ms(void)
{
    return (unsigned long)syscall3(SYS_TIME, 0, 0, 0);
}

static inline long getpid(void)
{
    return syscall3(SYS_GETPID, 0, 0, 0);
}

static inline void yield(void)
{
    syscall3(SYS_YIELD, 0, 0, 0);
}

static inline size_t strlen(const char *s)
{
    size_t n = 0;
    while (s[n] != '\0') {
        n++;
    }
    return n;
}

static inline void print(const char *text)
{
    write(text, strlen(text));
}

static inline void print_char(char c)
{
    write(&c, 1);
}

static inline void print_number(unsigned long value)
{
    char digits[21];
    size_t at = sizeof digits;
    do {
        digits[--at] = (char)('0' + value % 10);
        value /= 10;
    } while (value != 0);
    write(digits + at, sizeof digits - at);
}

#endif /* AUREON_USER_AUREON_H */
