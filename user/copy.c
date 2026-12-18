/*
 * user/copy.c - Copy a file through descriptors: copy from to. Reads a
 * small block at a time, so a file of any size goes through.
 */
#include "aureon.h"

static int fail(const char *what, long error)
{
    print("copy: ");
    print(what);
    print(": ");
    print(error_name(error));
    print("\n");
    return 1;
}

int main(int argc, char **argv)
{
    if (argc != 3) {
        print("usage: copy from to\n");
        return 2;
    }
    const long in = open(argv[1], OPEN_READ);
    if (in < 0) {
        return fail(argv[1], in);
    }
    const long out = open(argv[2], OPEN_WRITE);
    if (out < 0) {
        close(in);
        return fail(argv[2], out);
    }
    char block[100];
    unsigned long total = 0;
    long got;
    while ((got = read(in, block, sizeof block)) > 0) {
        const long put = write_fd(out, block, (size_t)got);
        if (put < 0) {
            close(in);
            close(out);
            return fail(argv[2], put);
        }
        total += (unsigned long)got;
    }
    close(in);
    close(out);
    if (got < 0) {
        return fail(argv[1], got);
    }
    print("copy: ");
    print_number(total);
    print(" bytes\n");
    return 0;
}
