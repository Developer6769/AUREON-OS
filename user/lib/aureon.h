/*
 * user/lib/aureon.h - What a user program needs to talk to the AUREON OS kernel:
 * the system calls of kernel/process/syscall.h, and a few helpers. No C library.
 *
 * A program defines int main(int argc, char **argv); crt0.c starts it and
 * passes its return value to exit().
 */
#ifndef AUREON_USER_AUREON_H
#define AUREON_USER_AUREON_H

#include <stddef.h>
#include <stdint.h>

#define SYS_EXIT         0
#define SYS_WRITE        1
#define SYS_READ_KEY     2
#define SYS_SLEEP        3
#define SYS_TIME         4
#define SYS_GETPID       5
#define SYS_YIELD        6
#define SYS_READ_FILE    7
#define SYS_WRITE_FILE   8
#define SYS_APPEND_FILE  9
#define SYS_LIST         10
#define SYS_POLL_KEY     11
#define SYS_CLEAR        12
#define SYS_MOVE_CURSOR  13
#define SYS_SCREEN_SIZE  14
#define SYS_SPAWN        15
#define SYS_WAIT         16
#define SYS_OPEN         17
#define SYS_CLOSE        18
#define SYS_READ         19
#define SYS_WRITE_FD     20
#define SYS_SEEK         21
#define SYS_CHDIR        22
#define SYS_GETCWD       23
#define SYS_STAT         24
#define SYS_DUP          25
#define SYS_READDIR      26
#define SYS_WRITE_AT     27
#define SYS_SPAWN_IO     28
#define SYS_PIPE         29
#define SYS_KILL         30
#define SYS_READ_IN      31
#define SYS_REMOVE       32
#define SYS_MKDIR        33
#define SYS_MMAP         34
#define SYS_MUNMAP       35
#define SYS_CONNECT      36
#define SYS_LISTEN       37
#define SYS_ACCEPT       38
#define SYS_RESTRICT     39
#define SYS_CHMOD        40
#define SYS_GETUSER      41
#define SYS_LOOKUP       42
#define SYS_UDP_OPEN     43
#define SYS_UDP_SEND     44
#define SYS_UDP_RECEIVE  45
#define SYS_PING         46
#define SYS_TIMEOUT      47
#define SYS_SCREEN       48
#define SYS_DRAW         49
#define SYS_EVENT        50
#define SYS_READY        51
#define SYS_SHARE        52
#define SYS_SHARED       53
#define SYS_SPAWN_SHARED 54
#define SYS_POWER        55
#define SYS_PASSWORD     56

/* Rights restrict_rights() gives up. */
#define DENY_WRITE   1ul /* changing files */
#define DENY_NETWORK 2ul
#define DENY_SPAWN   4ul  /* starting programs */
#define DENY_ROOT    8ul  /* run by root: files that not every user may use */
#define DENY_SCREEN  16ul /* taking the screen */

/* Errors (negative results). File errors are -100 minus the kernel's
 * enum vfs_error. */
#define ERR_BAD_CALL    (-1)
#define ERR_BAD_ADDRESS (-2)
#define ERR_ARGUMENTS   (-3)
#define ERR_CANNOT_RUN  (-4)
#define ERR_NOT_CHILD   (-5)
#define ERR_BAD_FD      (-6)
#define ERR_NO_FD       (-7)
#define ERR_BROKEN_PIPE (-8)
#define ERR_NO_MEMORY   (-9)
#define ERR_NETWORK     (-10)
#define ERR_REFUSED     (-11)
#define ERR_DENIED      (-12)
#define ERR_BUSY        (-13)
#define ERR_NOT_FOUND   (-101)
#define ERR_EXISTS      (-102)
#define ERR_NOT_DIR     (-103)
#define ERR_IS_DIR      (-104)
#define ERR_NO_OWNERS   (-118) /* chmod: the disk keeps none */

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

/* The environment, "NAME=value" strings ending with NULL (see crt0.c). */
extern char **environ;

/* Like spawn_program(), with an environment (NULL: an empty one). */
static inline long spawn_env(const char *path, char *const argv[], char *const envp[])
{
    return syscall3(SYS_SPAWN, (long)path, (long)argv, (long)envp);
}

/* The value of environment variable `name`, or NULL. */
static inline const char *getenv(const char *name)
{
    for (char **e = environ; e != NULL && *e != NULL; e++) {
        size_t i = 0;
        while (name[i] != '\0' && (*e)[i] == name[i]) {
            i++;
        }
        if (name[i] == '\0' && (*e)[i] == '=') {
            return *e + i + 1;
        }
    }
    return NULL;
}

/* Wait for child `id` to end: its exit status (0 to 255), or an error. */
static inline long wait_program(long id)
{
    return syscall3(SYS_WAIT, id, 0, 0);
}

/* The same for at most `ms` (not 0): ERR_BUSY if it still runs then. */
static inline long wait_some(long id, unsigned long ms)
{
    return syscall3(SYS_WAIT, id, (long)ms, 0);
}

/* Open files: a descriptor, or a negative error. */
#define OPEN_READ      0
#define OPEN_WRITE     1 /* made if missing, emptied */
#define OPEN_APPEND    2 /* made if missing, kept */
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

#define NAME_SIZE 257 /* room for any name readdir gives, with its '/' and NUL */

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

/* Spawn with an environment (NULL: none) and the child's standard input
 * and output taken from descriptors of ours (-1: our own). */
struct spawn_io {
    char *const *envp;
    long in_fd;
    long out_fd;
};

static inline long spawn_io(const char *path, char *const argv[], const struct spawn_io *io)
{
    return syscall3(SYS_SPAWN_IO, (long)path, (long)argv, (long)io);
}

struct spawn_share {
    struct spawn_io io;
    void *region; /* from share() */
};

/* As spawn_io; the program also gets the region. */
static inline long spawn_shared(const char *path, char *const argv[], const struct spawn_share *s)
{
    return syscall3(SYS_SPAWN_SHARED, (long)path, (long)argv, (long)s);
}

/* fds[0] reads what fds[1] writes. */
static inline long pipe(long fds[2])
{
    return syscall3(SYS_PIPE, (long)fds, 0, 0);
}

/* End a child program: it exits with status 137. */
static inline long kill(long id)
{
    return syscall3(SYS_KILL, id, 0, 0);
}

/* From standard input (a pipe, a file, or the keyboard): bytes read, 0 at
 * its end. */
static inline long read_in(void *buffer, size_t size)
{
    return syscall3(SYS_READ_IN, (long)buffer, (long)size, 0);
}

static inline long remove(const char *path)
{
    return syscall3(SYS_REMOVE, (long)path, 0, 0);
}

static inline long mkdir(const char *path)
{
    return syscall3(SYS_MKDIR, (long)path, 0, 0);
}

/* `length` bytes of zeroed memory (up to 64 MiB; 16 regions at once), its
 * pages given on first touch: the address, or a negative error. */
static inline long mmap(unsigned long length)
{
    return syscall3(SYS_MMAP, (long)length, 0, 0);
}

/* `length` bytes of zeroed memory (up to 8 MiB) that spawn_shared can hand to
 * programs: the address, or a negative error. munmap gives it back; the others
 * that have it keep it. */
static inline long share(unsigned long length)
{
    return syscall3(SYS_SHARE, (long)length, 0, 0);
}

/* The region this program was started with, and its length; ERR_ARGUMENTS if
 * there is none. Whoever else has it can change it at any time. */
static inline long shared(unsigned long *length)
{
    return syscall3(SYS_SHARED, (long)length, 0, 0);
}

/* A TCP connection to `host` (a name or a dotted address) and `port`:
 * a descriptor for read, write_fd and close. */
static inline long connect(const char *host, unsigned int port)
{
    return syscall3(SYS_CONNECT, (long)host, (long)port, 0);
}

/* Listen on TCP `port`: a descriptor for accept and close. */
static inline long listen(unsigned int port)
{
    return syscall3(SYS_LISTEN, (long)port, 0, 0);
}

/* Wait for the next connection to a listened port: its descriptor. A read
 * from it that gets nothing for `read_ms` fails (0: it waits on). */
static inline long accept(long fd, unsigned long read_ms)
{
    return syscall3(SYS_ACCEPT, fd, (long)read_ms, 0);
}

/* The IPv4 address of `host` (a name or a dotted address), 10.0.2.15 as
 * 0x0a00020f, or a negative error. */
static inline long lookup(const char *host)
{
    return syscall3(SYS_LOOKUP, (long)host, 0, 0);
}

#define UDP_MAX 1472 /* bytes in a datagram */

struct datagram {
    unsigned long address, port; /* the other side's */
    void *data;
    unsigned long size;       /* to send, or room to receive */
    unsigned long timeout_ms; /* to receive; 0: no limit */
};

/* Hold UDP `port` (0: any free one): a descriptor for udp_send,
 * udp_receive and close. */
static inline long udp_open(unsigned int port)
{
    return syscall3(SYS_UDP_OPEN, (long)port, 0, 0);
}

/* The size sent, or a negative error. */
static inline long udp_send(long fd, const struct datagram *d)
{
    return syscall3(SYS_UDP_SEND, fd, (long)d, 0);
}

/* Wait for a datagram: its size (what does not fit is dropped), with the
 * sender in `d`, or a negative error. */
static inline long udp_receive(long fd, struct datagram *d)
{
    return syscall3(SYS_UDP_RECEIVE, fd, (long)d, 0);
}

struct echo {
    unsigned long address, sequence, timeout_ms; /* at most 10000 ms */
    unsigned long rtt_ms, ttl;                   /* the reply's */
};

/* Send an ICMP echo request and wait for the reply: 0, or a negative
 * error (ERR_NETWORK: none came in time). */
static inline long ping(struct echo *e)
{
    return syscall3(SYS_PING, (long)e, 0, 0);
}

/* A read of connection `fd` that gets nothing for `ms` fails with
 * ERR_NETWORK (0: it waits on). */
static inline long timeout(long fd, unsigned long ms)
{
    return syscall3(SYS_TIMEOUT, fd, (long)ms, 0);
}

/* Take the whole screen, for draw() and wait_event(): 0, its width and
 * height in pixels in `size`. The console is back when it is given back or
 * the program ends. */
static inline long take_screen(unsigned long size[2])
{
    return syscall3(SYS_SCREEN, (long)size, 0, 0);
}

/* The same, or a change for who has it: what Ctrl+C does. */
#define CTRL_C_ENDS   0 /* this program, as take_screen() has it */
#define CTRL_C_IS_KEY 1 /* a key, 3; pressed again before that is read, it ends the program */
#define CTRL_C_NEVER  2 /* only ever a key: the screen is locked */
static inline long take_screen_keys(unsigned long size[2], int ctrl_c)
{
    return syscall3(SYS_SCREEN, (long)size, ctrl_c, 0);
}

/* 1 if `text` is the user's own password, 0 if not, a second later; with NULL,
 * whether there is one. ERR_DENIED without the screen. */
static inline long check_password(const char *text)
{
    return syscall3(SYS_PASSWORD, (long)text, 0, 0);
}

static inline void give_screen(void)
{
    syscall3(SYS_SCREEN, 0, 0, 0);
}

struct picture {
    const unsigned int *pixels; /* 0x00RRGGBB, row by row */
    unsigned long stride;       /* pixels from one row to the next */
    unsigned long x, y, width, height;
};

/* Copy the picture to the screen, on which all of it must lie. */
static inline long draw(const struct picture *p)
{
    return syscall3(SYS_DRAW, (long)p, 0, 0);
}

struct event {
    unsigned long timeout_ms, fds; /* to wait at most; pipes to wait for too, a bit each */
    long key;                      /* -1: none */
    unsigned long x, y;            /* the pointer */
    unsigned long buttons;         /* held: 1 left, 2 right, 4 middle */
    unsigned long clicks;          /* presses of the left button */
    long wheel;                    /* notches toward the user */
};

/* Wait for a key, the mouse, or a pipe that can be read: 1, or 0 after the
 * time. For the program that has the screen. */
static inline long wait_event(struct event *e)
{
    return syscall3(SYS_EVENT, (long)e, 0, 0);
}

/* Turn the machine off, or restart it; ERR_DENIED without the screen. */
static inline long power(int restart)
{
    return syscall3(SYS_POWER, restart, 0, 0);
}

/* Which of the pipe ends in the bits `fds` would not make a read, or the
 * write of a byte, wait. */
static inline long ready(unsigned long fds)
{
    return syscall3(SYS_READY, (long)fds, 0, 0);
}

/* An IPv4 address as 10.0.2.15. */
static inline void print_address(unsigned long address)
{
    for (int shift = 24; shift >= 0; shift -= 8) {
        print_number(address >> shift & 255);
        if (shift > 0) {
            print(".");
        }
    }
}

/* Give back a whole region from mmap, with the length given there. */
static inline long munmap(void *address, unsigned long length)
{
    return syscall3(SYS_MUNMAP, (long)address, (long)length, 0);
}

/* ---- Strings and memory ------------------------------------------------- */

static inline int strcmp(const char *a, const char *b)
{
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return (unsigned char)*a - (unsigned char)*b;
}

static inline int strncmp(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (a[i] != b[i] || a[i] == '\0') {
            return (unsigned char)a[i] - (unsigned char)b[i];
        }
    }
    return 0;
}

static inline char *strchr(const char *s, int c)
{
    for (;; s++) {
        if (*s == (char)c) {
            return (char *)s;
        }
        if (*s == '\0') {
            return NULL;
        }
    }
}

/* Whether `needle` occurs in `haystack`. */
static inline int contains(const char *haystack, const char *needle)
{
    const size_t n = strlen(needle);
    for (; *haystack != '\0'; haystack++) {
        if (strncmp(haystack, needle, n) == 0) {
            return 1;
        }
    }
    return n == 0;
}

/* Copy at most size - 1 bytes and a NUL; the length of `from`. */
static inline size_t copy_string(char *to, const char *from, size_t size)
{
    size_t n = 0;
    for (; from[n] != '\0'; n++) {
        if (n + 1 < size) {
            to[n] = from[n];
        }
    }
    if (size > 0) {
        to[n < size ? n : size - 1] = '\0';
    }
    return n;
}

/* A decimal number, or -1 if `text` is not one. */
static inline long parse_number(const char *text)
{
    long value = 0;
    if (*text == '\0') {
        return -1;
    }
    for (; *text != '\0'; text++) {
        if (*text < '0' || *text > '9' || value > 100000000) {
            return -1;
        }
        value = value * 10 + (*text - '0');
    }
    return value;
}

/* Write all of `text` to standard output. */
static inline void print_all(const char *text, size_t length)
{
    write(text, length);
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
    case ERR_BROKEN_PIPE:
        return "broken pipe";
    case ERR_NO_MEMORY:
        return "out of memory regions";
    case ERR_NETWORK:
        return "network error";
    case ERR_REFUSED:
        return "connection refused";
    case ERR_DENIED:
        return "not allowed";
    case ERR_BUSY:
        return "in use, or not there";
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
    case ERR_NO_OWNERS:
        return "permissions are fixed here";
    default:
        return "error";
    }
}

static inline long chmod(const char *path, unsigned long mode)
{
    return syscall3(SYS_CHMOD, (long)path, (long)mode, 0);
}

/* The user id (0: root), and its name into 16 bytes. */
static inline long getuser(char name[16])
{
    return syscall3(SYS_GETUSER, (long)name, 0, 0);
}

/* `name` in the user's home directory ($HOME, or root's /home), into `out`. */
static inline const char *home_path(const char *name, char *out, size_t size)
{
    const char *home = getenv("HOME");
    size_t n = 0;
    for (const char *c = home != NULL ? home : "/home"; *c != '\0' && n + 1 < size; c++) {
        out[n++] = *c;
    }
    for (const char *c = name; *c != '\0' && n + 1 < size; c++) {
        out[n++] = *c;
    }
    out[n] = '\0';
    return out;
}

/* Give up rights for good: `own` for this program, and `children` for
 * every program it starts from now on. */
static inline long restrict_rights(unsigned long own, unsigned long children)
{
    return syscall3(SYS_RESTRICT, (long)own, (long)children, 0);
}

/* "program: what: error" and a newline, in one write: what others print at the
 * same time does not land in it. A very long `what` is cut. */
static inline void print_error(const char *program, const char *what, long error)
{
    const char *const parts[] = {program, ": ", what, ": ", error_name(error), "\n"};
    char line[512];
    size_t n = 0;
    for (int i = 0; i < 6; i++) {
        const size_t end = i < 3 ? sizeof line - 128 : sizeof line; /* room for the reason */
        for (const char *c = parts[i]; *c != '\0' && n < end; c++) {
            line[n++] = *c;
        }
    }
    write(line, n);
}

#endif /* AUREON_USER_AUREON_H */
