/*
 * user/tests/hello.c - The first user program: greets, and shows its arguments.
 */
#include "aureon.h"

int main(int argc, char **argv)
{
    print("Hello from user mode! I am process ");
    print_number((unsigned long)getpid());
    print(".\n");
    for (int i = 1; i < argc; i++) {
        print("  argument ");
        print_number((unsigned long)i);
        print(": ");
        print(argv[i]);
        print("\n");
    }
    return 0;
}
