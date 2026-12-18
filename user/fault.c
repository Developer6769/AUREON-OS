/*
 * user/fault.c - Misbehaves on purpose, to show the kernel survives: writes
 * to address 0, or with "kernel", reads kernel memory, or with "code",
 * writes over its own code. With "pointers" it hands the kernel bad
 * pointers instead, each of which the system call must refuse.
 */
#include "aureon.h"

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

int main(int argc, char **argv)
{
    const char *what = argc > 1 ? argv[1] : "null";
    if (what[0] == 'd') {
        /* Its own directory, from the shell at start: a later cd in the
         * shell must not move where "mark" is looked for. Silent until
         * then: it runs in the background, beside the shell's prompt. */
        sleep_ms(2000);
        char text[32] = {0};
        const long got = read_file("mark", text, sizeof text - 1);
        print(got > 0 ? "fault: mark in my directory: " : "fault: no mark in my directory\n");
        print(got > 0 ? text : "");
        return got > 0 ? 0 : 1;
    }
    print("fault: about to break the rules (");
    print(what);
    print(")\n");
    if (what[0] == 'p') {
        return bad_pointers();
    }
    if (what[0] == 'k') {
        volatile const unsigned long *kernel = (const unsigned long *)0xffffffff80000000ul;
        print_number(*kernel);
    } else if (what[0] == 'c') {
        *(volatile unsigned char *)(uintptr_t)&main = 0xc3;
    } else {
        *(volatile int *)0 = 1;
    }
    print("fault: still running?\n");
    return 1;
}
