/*
 * user/tests/fault.c - Misbehaves on purpose, to show the kernel survives: writes
 * to address 0, or with "kernel", reads kernel memory, or with "code",
 * writes over its own code, or with "tables", asks the processor where the
 * kernel's interrupt table is. With "pointers" it hands the kernel bad
 * pointers instead, each of which the system call must refuse; with
 * "files", breaks each rule of open files once; with "images", starts
 * program files made to do harm; with "on-disk", writes at offsets of
 * a file on the disk; with "loop", never enters the kernel again; with
 * "many", runs 40 programs at once; with "power", tries to turn the machine
 * off; with "hang", keeps the screen and reads no key.
 */
#include "aureon.h"
#include "window.h"

#define KERNEL_ADDRESS   0xffffffff80000000ul
#define UNMAPPED_ADDRESS 0x0000100000000000ul

/* Print what one system call with a bad pointer returned. */
static int expect_refused(const char *call, long result)
{
    print(call);
    print(": ");
    print(result == ERR_BAD_ADDRESS ? "refused" : "ACCEPTED");
    print("\n");
    return result == ERR_BAD_ADDRESS ? 0 : 1;
}

static int bad_pointers(void)
{
    static char buffer[64];
    const void *kernel = (const void *)KERNEL_ADDRESS;
    const char *unmapped = (const char *)UNMAPPED_ADDRESS;
    int wrong = 0;
    wrong += expect_refused("write from the kernel", write(kernel, 16));
    wrong += expect_refused("write past a mapped page", write(buffer, 1ul << 20));
    wrong += expect_refused("read_file into the kernel",
                            read_file("/bin/hello", (void *)KERNEL_ADDRESS, 64));
    wrong +=
        expect_refused("read_file into code", read_file("/bin/hello", (void *)&expect_refused, 64));
    wrong += expect_refused("read_file from an unmapped path", read_file(unmapped, buffer, 64));
    /* Part of a file: exactly what was asked for, from its start. */
    char head[16];
    const long got = read_file("/bin/hello", head, sizeof head);
    const int right = got == (long)sizeof head && head[0] == 0x7f && head[1] == 'E' &&
                      head[2] == 'L' && head[3] == 'F';
    print(right ? "read_file of 16 bytes: 16, from the start\n" : "read_file of 16 bytes: WRONG\n");
    wrong += right ? 0 : 1;
    wrong += expect_refused("write_file from the kernel", write_file("/tmp/bad", kernel, 64));
    wrong += expect_refused("list into the kernel", list("/", (char *)KERNEL_ADDRESS, 64));
    print(wrong == 0 ? "fault: every bad pointer was refused\n"
                     : "fault: a bad pointer got through\n");
    return wrong == 0 ? 0 : 1;
}

/* Print whether `result` is the error `expected`. */
static int expect_error(const char *what, long result, long expected)
{
    print(what);
    print(result == expected ? ": refused\n" : ": WRONG\n");
    return result == expected ? 0 : 1;
}

/* write_at in a new file: "abcdef", then "XY" at 2 and "Z" at 8 (past a
 * 2-byte hole). Prints `right` if it holds that. */
static int write_at_rules(const char *path, const char *right)
{
    const long w = open(path, OPEN_WRITE);
    write_fd(w, "abcdef", 6);
    const long placed =
        seek(w, 2) == 2 && write_at(w, "XY", 2) == 2 && seek(w, 8) == 8 && write_at(w, "Z", 1) == 1;
    close(w);
    char at[16] = {0};
    const long size = read_file(path, at, sizeof at);
    const int written = placed && size == 9 && at[0] == 'a' && at[2] == 'X' && at[3] == 'Y' &&
                        at[5] == 'f' && at[6] == 0 && at[7] == 0 && at[8] == 'Z';
    print(written ? right : "write_at: WRONG\n");
    return written ? 0 : 1;
}

/* The rules of open files, each broken once. */
static int bad_files(void)
{
    char small[2];
    int wrong = 0;
    wrong += expect_error("read from a closed descriptor", read(5, small, 1), ERR_BAD_FD);
    wrong += expect_error("descriptor out of range", close(99), ERR_BAD_FD);
    wrong += expect_error("open a directory", open("/bin", OPEN_READ), ERR_IS_DIR);
    wrong += expect_error("open a missing file", open("/no/such", OPEN_READ), ERR_NOT_FOUND);
    wrong += expect_error("open with a bad mode", open("/bin/hello", 7), ERR_ARGUMENTS);
    const long out = open("/bin/hello", OPEN_APPEND); /* existing: left as it is */
    wrong += expect_error("read from a file opened to write", read(out, small, 1), ERR_BAD_FD);
    close(out);
    wrong += expect_error("chdir to a file", chdir("/bin/hello"), ERR_NOT_DIR);
    wrong += expect_error("getcwd into 1 byte", getcwd(small, 1), ERR_ARGUMENTS);
    long last = 0;
    for (int i = 0; i < 17 && last >= 0; i++) {
        last = open("/bin/hello", OPEN_READ);
    }
    wrong += expect_error("a file too many", last, ERR_NO_FD);
    for (long fd = 0; fd < 16; fd++) {
        close(fd);
    }
    /* chdir is the program's own: a relative open follows it. */
    char where[64];
    const long length = chdir("/bin") == 0 ? getcwd(where, sizeof where) : -1;
    const long hello = open("hello", OPEN_READ);
    const int moved = length == 4 && hello >= 0;
    print(moved ? "chdir /bin, then open hello: found\n" : "chdir /bin, then open hello: WRONG\n");
    wrong += moved ? 0 : 1;
    /* stat agrees with the directory, and with the bytes a read finds. */
    struct file_stat dir, file;
    unsigned long bytes = 0;
    const long fd = open("/bin/hello", OPEN_READ);
    for (long got; (got = read(fd, where, sizeof where)) > 0;) {
        bytes += (unsigned long)got;
    }
    close(fd);
    const int agrees = stat("/bin", &dir) == 0 && dir.directory == 1 && stat("hello", &file) == 0 &&
                       file.directory == 0 && file.size == bytes;
    print(agrees ? "stat: /bin a directory, hello's size its bytes\n" : "stat: WRONG\n");
    wrong += agrees ? 0 : 1;
    wrong += expect_error("stat into the kernel", stat("hello", (struct file_stat *)KERNEL_ADDRESS),
                          ERR_BAD_ADDRESS);
    /* dup: a second descriptor on the same open file, sharing its offset. */
    const long first = open("/bin/hello", OPEN_READ);
    char a[4] = {0}, b[4] = {0}, c[4] = {0};
    read(first, a, 2); /* "\x7fE" */
    const long second = dup(first);
    read(second, b, 2);                  /* "LF": the copy goes on from where the first was */
    const long more = read(first, c, 2); /* 2, 1 (64-bit, little-endian): the offset is shared */
    const int dupped = second > first && more == 2 && a[0] == 0x7f && b[0] == 'L' && b[1] == 'F' &&
                       c[0] == 2 && c[1] == 1;
    print(dupped ? "dup: a second descriptor, one shared offset\n" : "dup: WRONG\n");
    wrong += dupped ? 0 : 1;
    close(second);
    close(first);
    wrong += expect_error("dup a closed descriptor", dup(6), ERR_BAD_FD);
    /* readdir: /bin's entries one by one, hello among them, then 0. */
    const long listing = open("/bin", OPEN_DIRECTORY);
    long entries = 0, found = 0, got;
    while ((got = readdir(listing, where, sizeof where)) > 0) {
        entries++;
        found += got == 5 && where[0] == 'h' && where[1] == 'e' && where[4] == 'o';
    }
    const int listed = listing >= 0 && got == 0 && entries > 1 && found == 1;
    print(listed ? "readdir /bin: every entry once, hello among them\n" : "readdir: WRONG\n");
    wrong += listed ? 0 : 1;
    wrong += expect_error("read from a directory", read(listing, small, 1), ERR_BAD_FD);
    close(listing);
    const long again = open("/bin", OPEN_DIRECTORY);
    wrong += expect_error("readdir into 1 byte", readdir(again, small, 1), ERR_ARGUMENTS);
    close(again);
    wrong +=
        expect_error("open a file as a directory", open("/bin/hello", OPEN_DIRECTORY), ERR_NOT_DIR);
    wrong += write_at_rules("/tmp/at", "write_at: over the middle, and past the end with zeros\n");
    const long r = open("/tmp/at", OPEN_READ);
    wrong += expect_error("write_at a file opened to read", write_at(r, "q", 1), ERR_BAD_FD);
    close(r);
    print(wrong == 0 ? "fault: every file rule held\n" : "fault: a file rule was broken\n");
    return wrong == 0 ? 0 : 1;
}

/* Write /tmp/image: a program of one segment of `memory` bytes that ends at
 * `end`, whose last 12 bytes make system call `number`. Start it, and give
 * what that returned, or the exit status if it ran. */
static long run_image(unsigned long end, unsigned long memory, unsigned char number)
{
    static struct {
        unsigned char ident[16];
        unsigned short type, machine;
        unsigned int version;
        unsigned long entry, program_headers, section_headers;
        unsigned int flags;
        unsigned short size, header_size, header_count, unused[3];
        unsigned int segment_type, segment_flags;
        unsigned long offset, address, physical, file_size, memory_size, align;
        unsigned char code[12];
    } image = {
        .ident = {0x7f, 'E', 'L', 'F', 2, 1, 1},
        .type = 2, /* loaded where it says */
        .machine = 62,
        .version = 1,
        .program_headers = 64,
        .size = 64,
        .header_size = 56,
        .header_count = 1,
        .segment_type = 1,
        .segment_flags = 5, /* read, execute */
        .offset = 120,
        .file_size = 12,
        .code = {0xb8, 0, 0, 0, 0, 0xbf, 9, 0, 0, 0, 0xcd, 0x80}, /* mov eax; mov edi, 9; int */
    };
    char *const argv[] = {"image", NULL};
    image.entry = image.address = end - memory;
    image.memory_size = memory;
    image.code[1] = number;
    const long written = write_file("/tmp/image", &image, sizeof image);
    const long id = written < 0 ? written : spawn_program("/tmp/image", argv);
    remove("/tmp/image");
    return id > 0 ? wait_program(id) : id;
}

/* Program files made to harm the kernel, or to take all its memory. */
static int bad_images(void)
{
    int wrong = 0;
    const long ran = run_image(0x400000 + 12, 12, SYS_EXIT);
    print(ran == 9 ? "a made program: ran\n" : "a made program: WRONG\n");
    wrong += ran == 9 ? 0 : 1;
    /* Its system call would return to 0x800000000000, which is no address:
     * the CPU then faults in the kernel, not in the program. */
    wrong += expect_error("a program at the end of the address space",
                          run_image(1ul << 47, 12, SYS_GETPID), ERR_CANNOT_RUN);
    wrong += expect_error("a program of 40 MiB", run_image(0x400000 + (40ul << 20), 40ul << 20, 0),
                          ERR_CANNOT_RUN);
    print(wrong == 0 ? "fault: every bad program was refused\n"
                     : "fault: a bad program was started\n");
    return wrong == 0 ? 0 : 1;
}

/* 40 children asleep at once, more than the 16 threads the whole system
 * once had room for; each must start, and end with its own status. */
#define MANY 40

static int many(void)
{
    char *const argv[] = {"fault", "sleeper", NULL};
    long ids[MANY];
    int started = 0, ended = 0;
    for (int i = 0; i < MANY; i++) {
        ids[i] = spawn_program("/bin/fault", argv);
        started += ids[i] > 0;
    }
    for (int i = 0; i < MANY; i++) {
        ended += ids[i] > 0 && wait_program(ids[i]) == 7;
    }
    print("fault: ");
    print_number((unsigned long)started);
    print(" programs at once, ");
    print_number((unsigned long)ended);
    print(" ended as they should\n");
    return started == MANY && ended == MANY ? 0 : 1;
}

/* What a program can do to desk with its window: write nonsense wherever it
 * can, print a lot, and then neither read nor end. */
static int bad_window(void)
{
    static char noise[4096];
    struct window_memory *w = window_open();
    if (w == NULL) {
        return 1;
    }
    unsigned int random = 1;
    for (int round = 0; round < 64; round++) {
        volatile unsigned int *words = (volatile unsigned int *)w;
        for (size_t i = 0; i < sizeof *w / sizeof *words; i += 1 + (size_t)round) {
            words[i] = random = random * 1664525u + 1013904223u;
        }
        for (size_t i = 0; i < sizeof noise; i++) {
            random = random * 1664525u + 1013904223u;
            noise[i] = i % 8 == 0 ? 27 : i % 8 == 1 ? '[' : (char)(random >> 24);
        }
        write(noise, sizeof noise);
    }
    w->opened = 1;
    window_show();
    for (;;) {
        w->tail = random = random * 1664525u + 1013904223u;
        sleep_ms(10);
    }
}

int main(int argc, char **argv)
{
    const char *what = argc > 1 ? argv[1] : "null";
    if (what[0] == 'd') {
        /* Its own directory, from the shell at start: a later cd in the
         * shell must not move where "mark" is looked for. Silent until
         * then: it runs in the background, beside the shell's prompt, while the
         * test types two more lines (2 s, more on a busy machine). */
        sleep_ms(6000);
        const int kept = syscall3(SYS_CLEAR, 0, 0, 0) == ERR_DENIED &&
                         syscall3(SYS_MOVE_CURSOR, 0, 0, 0) == ERR_DENIED;
        print(kept ? "fault: the screen is not a background program's\n"
                   : "fault: a background program cleared the screen\n");
        char text[32] = {0};
        const long got = read_file("mark", text, sizeof text - 1);
        print(got > 0 ? "fault: mark in my directory: " : "fault: no mark in my directory\n");
        print(got > 0 ? text : "");
        return got > 0 ? 0 : 1;
    }
    if (what[0] == 's') { /* one of many()'s */
        sleep_ms(1500);
        return 7;
    }
    if (what[0] == 'w') {
        return bad_window();
    }
    if (what[0] == 'm') {
        return many();
    }
    print("fault: about to break the rules (");
    print(what);
    print(")\n");
    if (strcmp(what, "power") == 0) { /* without the screen */
        print_error("fault", "power", power(0));
        return 1;
    }
    if (strcmp(what, "hang") == 0) { /* with the screen, and Ctrl+C a key it never reads */
        unsigned long size[2];
        print_error("fault", "password", check_password("x"));
        if (take_screen_keys(size, 3) != ERR_ARGUMENTS ||
            take_screen_keys(size, CTRL_C_IS_KEY) != 0) {
            return 1;
        }
        for (;;) {
            sleep_ms(1000);
        }
    }
    if (what[0] == 'p') {
        return bad_pointers();
    }
    if (what[0] == 'f') {
        return bad_files();
    }
    if (what[0] == 'i') {
        return bad_images();
    }
    if (what[0] == 'q') {
        /* A name that would be two commands on a command line. */
        return write_file("/zz\" | echo injected \"", "x", 1) == 1 ? 0 : 1;
    }
    if (what[0] == 'o') {
        const int bad = write_at_rules("/disk/at", "write_at on the disk: the same\n");
        remove("/disk/at");
        return bad;
    }
    if (what[0] == 'l') {
        for (;;) {
            __asm__ volatile("" ::: "memory");
        }
    }
    if (what[0] == 'k') {
        volatile const unsigned long *kernel = (const unsigned long *)0xffffffff80000000ul;
        print_number(*kernel);
    } else if (what[0] == 't') {
        struct __attribute__((packed)) {
            unsigned short limit;
            unsigned long base;
        } table;
        __asm__ volatile("sidt %0" : "=m"(table));
        print_number(table.base);
    } else if (what[0] == 'c') {
        *(volatile unsigned char *)(uintptr_t)&main = 0xc3;
    } else {
        *(volatile int *)0 = 1;
    }
    print("fault: still running?\n");
    return 1;
}
