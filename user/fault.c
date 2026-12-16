/*
 * user/fault.c - Misbehaves on purpose, to show the kernel survives: writes
 * to address 0, or with "kernel", reads kernel memory, or with "code",
 * writes over its own code.
 */
#include "aureon.h"

int main(int argc, char **argv)
{
    const char *what = argc > 1 ? argv[1] : "null";
    print("fault: about to break the rules (");
    print(what);
    print(")\n");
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
