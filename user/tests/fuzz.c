/*
 * user/tests/fuzz.c - System calls with random arguments: every answer is fine as
 * long as the kernel keeps to its own memory and goes on.
 *
 *   fuzz [SEED]     8 programs in turn, 4000 calls each; the seed (the clock
 *                   without one) gives the same calls again
 *   fuzz SEED run   one of those programs
 *
 * Left out: calls that wait for a key, a child, a connection or a pipe, that
 * end the program, that write to the console, or that take the program's own
 * rights. The programs may not use the network or start others, and work in
 * /tmp/fuzz with names from there. A name can still come out of what the
 * kernel answered, so this is for a test machine.
 */
#include "aureon.h"

#define RUNS  8
#define CALLS 4000
#define GUARD 0x5a

static unsigned long state;

static unsigned long next_random(void)
{
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return state;
}

/* What the kernel may write to, between two guards that it may not. */
static struct {
    unsigned char before[4096];
    unsigned char bytes[8192];
    unsigned char after[4096];
} area;

static const char *const names[] = {
    "/tmp/fuzz", "/tmp/fuzz/a", "/tmp/fuzz/b", "/tmp/fuzz/d", "/tmp/fuzz/d/e", "a", "", ".", "d//e",
};

/* No pointers in it: a table of them is written to at the start, to add
 * the program's address (crt0.c), and so lies in writable memory. */
static const char read_only[64] = "nothing is written here";

static long random_number(void)
{
    static const long edges[] = {
        0,
        1,
        -1,
        2,
        7,
        8,
        4095,
        4096,
        4097,
        0x7fffffff,
        0x80000000,
        0xffffffff,
        1l << 47,
        -(1l << 47),
        1l << 62,
        (1l << 47) - 4096,
        (long)(1ul << 63),
        (long)(~0ul >> 1),
    };
    const unsigned long r = next_random();
    switch (r % 4) {
    case 0:
        return edges[(r >> 8) % (sizeof edges / sizeof edges[0])];
    case 1:
        return (long)((r >> 8) % 16);
    case 2:
        return (long)((r >> 8) % 9000);
    default:
        return (long)next_random();
    }
}

/* A place in the area or a name mostly; or read-only memory, code, the
 * kernel, or a number. */
static long random_pointer(void)
{
    const unsigned long r = next_random();
    switch (r % 16) {
    case 0:
        return (long)read_only;
    case 1:
        return (long)&random_number; /* code */
    case 2:
        return (long)(0xffffffff80000000ul + (r >> 8) % 0x400000);
    case 3:
        return random_number();
    case 4:
    case 5:
    case 6:
    case 7:
    case 8:
        return (long)(area.bytes + (r >> 8) % sizeof area.bytes);
    default:
        return (long)names[(r >> 8) % (sizeof names / sizeof names[0])];
    }
}

static long random_argument(void)
{
    return next_random() % 2 == 0 ? random_pointer() : random_number();
}

/* A size that fits behind `pointer` if it is in the area, so that a write
 * past the size shows in the guard. */
static long size_behind(long pointer)
{
    const unsigned long at = (unsigned long)pointer - (unsigned long)area.bytes;
    return at < sizeof area.bytes ? (long)(next_random() % (sizeof area.bytes - at + 1))
                                  : random_number();
}

static int guards_whole(void)
{
    for (size_t i = 0; i < sizeof area.before; i++) {
        if (area.before[i] != GUARD || area.after[i] != GUARD) {
            return 0;
        }
    }
    return 1;
}

static int run(void)
{
    /* READ_KEY, POLL_KEY, READ_IN, WAIT, ACCEPT, SLEEP, EXIT, WRITE, CLEAR, MOVE_CURSOR,
     * RESTRICT and POWER are not here; PIPE has its own case below. */
    static const unsigned char calls[] = {
        SYS_TIME,        SYS_GETPID,  SYS_YIELD,       SYS_READ_FILE,    SYS_WRITE_FILE,
        SYS_APPEND_FILE, SYS_LIST,    SYS_SCREEN_SIZE, SYS_SPAWN,        SYS_OPEN,
        SYS_CLOSE,       SYS_READ,    SYS_WRITE_FD,    SYS_SEEK,         SYS_CHDIR,
        SYS_GETCWD,      SYS_STAT,    SYS_DUP,         SYS_READDIR,      SYS_WRITE_AT,
        SYS_SPAWN_IO,    SYS_PIPE,    SYS_KILL,        SYS_REMOVE,       SYS_MKDIR,
        SYS_MMAP,        SYS_MUNMAP,  SYS_CONNECT,     SYS_LISTEN,       SYS_CHMOD,
        SYS_GETUSER,     SYS_LOOKUP,  SYS_UDP_OPEN,    SYS_UDP_SEND,     SYS_UDP_RECEIVE,
        SYS_PING,        SYS_TIMEOUT, SYS_SCREEN,      SYS_DRAW,         SYS_EVENT,
        SYS_READY,       SYS_SHARE,   SYS_SHARED,      SYS_SPAWN_SHARED, 200,
    };
    for (size_t i = 0; i < sizeof area.before; i++) {
        area.before[i] = area.after[i] = GUARD;
    }
    const long id = getpid();
    if (chdir("/tmp/fuzz") != 0 || restrict_rights(DENY_NETWORK | DENY_SPAWN, 0) != 0) {
        return 2;
    }
    for (int i = 0; i < CALLS; i++) {
        const long number = calls[next_random() % sizeof calls];
        long a = random_argument(), b = random_argument(), c = random_argument();
        switch (number) {
        case SYS_READ_FILE:
        case SYS_LIST:
        case SYS_READ:
        case SYS_WRITE_FD:
        case SYS_WRITE_FILE:
        case SYS_APPEND_FILE:
            b = random_pointer();
            c = size_behind(b);
            break;
        case SYS_GETCWD:
            a = random_pointer();
            b = size_behind(a);
            break;
        case SYS_SCREEN_SIZE:
        case SYS_STAT:
        case SYS_READDIR:
        case SYS_GETUSER:
        case SYS_WRITE_AT:
            /* Their sizes are fixed or come last: well inside the area. */
            a = next_random() % 4 == 0 ? random_argument() : (long)names[next_random() % 9];
            b = (long)(area.bytes + next_random() % 4096);
            c = (long)(area.bytes + next_random() % 4096);
            break;
        case SYS_EVENT: /* it may wait, but not for long */
            a = (long)(area.bytes + 8 * (next_random() % 512));
            *(unsigned long *)a = next_random() % 20;
            break;
        case SYS_PIPE: {
            /* An end left open could make a later read wait for ever. */
            long ends[2];
            if (next_random() % 2 == 0) {
                if (pipe(ends) == 0) {
                    close(ends[0]);
                    close(ends[1]);
                }
                continue;
            }
            a = (long)(0xffffffff80000000ul + next_random() % 4096);
            break;
        }
        default:
            break;
        }
        if (number == SYS_READ || number == SYS_DUP) {
            a = 3 + (long)(next_random() % 32); /* never the keyboard */
        }
        syscall3(number, a, b, c);
        if (getpid() != id || (i % 64 == 0 && !guards_whole())) {
            print("fuzz: FAILED: the kernel wrote where it may not, after call ");
            print_number((unsigned long)number);
            print("\n");
            return 1;
        }
    }
    return guards_whole() ? 0 : 1;
}

static unsigned long number_of(const char *text)
{
    unsigned long value = 0;
    while (*text >= '0' && *text <= '9') {
        value = value * 10 + (unsigned long)(*text++ - '0');
    }
    return value;
}

int main(int argc, char **argv)
{
    unsigned long seed = argc > 1 ? number_of(argv[1]) : (unsigned long)time_ms();
    if (argc == 3) {
        state = seed * 0x9e3779b97f4a7c15ul + 1;
        return run();
    }
    mkdir("/tmp/fuzz");
    print("fuzz: seed ");
    print_number(seed);
    print("\n");
    for (int i = 0; i < RUNS; i++) {
        char text[21];
        size_t at = sizeof text - 1;
        text[at] = '\0';
        unsigned long value = seed + (unsigned long)i;
        do {
            text[--at] = (char)('0' + value % 10);
            value /= 10;
        } while (value != 0);
        char *const args[] = {"fuzz", text + at, "run", NULL};
        const long child = spawn_program("/bin/fuzz", args);
        const long status = child < 0 ? child : wait_program(child);
        if (status != 0) {
            print("fuzz: FAILED: the program with seed ");
            print(text + at);
            print(" did not end well\n");
            return 1;
        }
    }
    static const char *const made[] = {"/tmp/fuzz/d/e", "/tmp/fuzz/d", "/tmp/fuzz/a", "/tmp/fuzz/b",
                                       "/tmp/fuzz"};
    for (size_t i = 0; i < sizeof made / sizeof made[0]; i++) {
        remove(made[i]); /* what is there of them */
    }
    print("fuzz: 32000 random system calls, and the kernel goes on\n");
    return 0;
}
