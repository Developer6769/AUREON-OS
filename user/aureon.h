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

#define SYS_EXIT        0
#define SYS_WRITE       1
#define SYS_READ_KEY    2
#define SYS_SLEEP       3
#define SYS_TIME        4
#define SYS_GETPID      5
#define SYS_YIELD       6
#define SYS_READ_FILE   7
#define SYS_WRITE_FILE  8
#define SYS_APPEND_FILE 9
#define SYS_LIST        10
#define SYS_POLL_KEY    11
#define SYS_CLEAR       12
#define SYS_MOVE_CURSOR 13
#define SYS_SCREEN_SIZE 14
#define SYS_SPAWN       15
#define SYS_WAIT        16
#define SYS_OPEN        17
#define SYS_CLOSE       18
#define SYS_READ        19
#define SYS_WRITE_FD    20
#define SYS_SEEK        21
#define SYS_CHDIR       22
#define SYS_GETCWD      23
#define SYS_STAT        24
#define SYS_DUP         25
#define SYS_READDIR     26
#define SYS_WRITE_AT    27

/* Errors (negative results). File errors are -100 minus the kernel's
 * enum vfs_error. */
#define ERR_BAD_CALL    (-1)
#define ERR_BAD_ADDRESS (-2)
#define ERR_ARGUMENTS   (-3)
#define ERR_CANNOT_RUN  (-4)
#define ERR_NOT_CHILD   (-5)
#define ERR_BAD_FD      (-6)
#define ERR_NO_FD       (-7)
#define ERR_NOT_FOUND   (-101)
#define ERR_EXISTS      (-102)
#define ERR_NOT_DIR     (-103)
#define ERR_IS_DIR      (-104)

/* Keys read_key() and poll_key() return besides ASCII. */
#define KEY_UP    0x80
#define KEY_DOWN  0x81
#define KEY_LEFT  0x82
#define KEY_RIGHT 0x83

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

/* Read up to `size` bytes of the file at `path`: the count, or an error. */
static inline long read_file(const char *path, void *buffer, size_t size)
{
    return syscall3(SYS_READ_FILE, (long)path, (long)buffer, (long)size);
}

/* Replace (or add to) the file at `path`: the size written, or an error. */
static inline long write_file(const char *path, const void *data, size_t size)
{
    return syscall3(SYS_WRITE_FILE, (long)path, (long)data, (long)size);
}

static inline long append_file(const char *path, const void *data, size_t size)
{
    return syscall3(SYS_APPEND_FILE, (long)path, (long)data, (long)size);
}

/* A directory's entries, one a line, directories ending in '/'. */
static inline long list(const char *path, char *buffer, size_t size)
{
    return syscall3(SYS_LIST, (long)path, (long)buffer, (long)size);
}

/* A key if one is waiting, otherwise -1 at once. */
static inline int poll_key(void)
{
    return (int)syscall3(SYS_POLL_KEY, 0, 0, 0);
}

static inline void clear_screen(void)
{
    syscall3(SYS_CLEAR, 0, 0, 0);
}

static inline void move_cursor(unsigned int x, unsigned int y)
{
    syscall3(SYS_MOVE_CURSOR, (long)x, (long)y, 0);
}

static inline void screen_size(unsigned int *columns, unsigned int *rows)
{
    const long size = syscall3(SYS_SCREEN_SIZE, 0, 0, 0);
    *columns = (unsigned int)(size >> 16);
    *rows = (unsigned int)(size & 0xffff);
}

/* Start the program file at `path` with the NULL-ended `argv` (argv[0]
 * included) as a child; its id, or a negative error. */
static inline long spawn_program(const char *path, char *const argv[])
{
    return syscall3(SYS_SPAWN, (long)path, (long)argv, 0);
}

/* Wait for child `id` to end: its exit status (0 to 255), or an error. */
static inline long wait_program(long id)
{
    return syscall3(SYS_WAIT, id, 0, 0);
}

/* Open files: a descriptor, or a negative error. */
#define OPEN_READ   0
#define OPEN_WRITE  1 /* made if missing, emptied */
#define OPEN_APPEND 2 /* made if missing, kept */
#define OPEN_DIRECTORY 3 /* a directory, for readdir */

static inline long open(const char *path, int mode)
{
    return syscall3(SYS_OPEN, (long)path, mode, 0);
}

static inline long close(long fd)
{
    return syscall3(SYS_CLOSE, fd, 0, 0);
}

/* Bytes read from where the last read ended; 0 at the end of the file. */
static inline long read(long fd, void *buffer, size_t size)
{
    return syscall3(SYS_READ, fd, (long)buffer, (long)size);
}

/* Add to the end of a file opened for writing or appending. */
static inline long write_fd(long fd, const void *data, size_t size)
{
    return syscall3(SYS_WRITE_FD, fd, (long)data, (long)size);
}

static inline long seek(long fd, unsigned long offset)
{
    return syscall3(SYS_SEEK, fd, (long)offset, 0);
}

static inline long chdir(const char *path)
{
    return syscall3(SYS_CHDIR, (long)path, 0, 0);
}

static inline long getcwd(char *buffer, size_t size)
{
    return syscall3(SYS_GETCWD, (long)buffer, (long)size, 0);
}

struct file_stat {
    unsigned long size;
    unsigned long directory; /* 1 for a directory */
};

static inline long stat(const char *path, struct file_stat *out)
{
    return syscall3(SYS_STAT, (long)path, (long)out, 0);
}

/* Another descriptor for the same file; its read offset is its own. */
static inline long dup(long fd)
{
    return syscall3(SYS_DUP, fd, 0, 0);
}

/* The next entry of a directory opened with OPEN_DIRECTORY: its name (with
 * '/' after a directory's) and NUL; its length, 0 after the last. */
static inline long readdir(long fd, char *buffer, size_t size)
{
    return syscall3(SYS_READDIR, fd, (long)buffer, (long)size);
}

/* Write at the offset seek set (opened to write or append), over what is
 * there; the offset moves past it. */
static inline long write_at(long fd, const void *data, size_t size)
{
    return syscall3(SYS_WRITE_AT, fd, (long)data, (long)size);
}

static inline const char *error_name(long error)
{
    switch (error) {
    case ERR_ARGUMENTS:
        return "bad arguments";
    case ERR_CANNOT_RUN:
        return "cannot run";
    case ERR_BAD_FD:
        return "bad file descriptor";
    case ERR_NO_FD:
        return "too many open files";
    case ERR_NOT_CHILD:
        return "not a child";
    case ERR_BAD_ADDRESS:
        return "bad address";
    case ERR_NOT_FOUND:
        return "no such file or directory";
    case ERR_EXISTS:
        return "already exists";
    case ERR_NOT_DIR:
        return "not a directory";
    case ERR_IS_DIR:
        return "is a directory";
    default:
        return "error";
    }
}

#endif /* AUREON_USER_AUREON_H */
