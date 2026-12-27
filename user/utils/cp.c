/*
 * user/utils/cp.c - Copy a file: cp from to. With mv as its name (see mv.c),
 * the original is removed once the copy is whole.
 */
#include "aureon.h"

int copy_file(const char *program, const char *from, const char *to);

int copy_file(const char *program, const char *from, const char *to)
{
    const long in = open(from, OPEN_READ);
    if (in < 0) {
        print_error(program, from, in);
        return 1;
    }
    const long out = open(to, OPEN_WRITE);
    if (out < 0) {
        close(in);
        print_error(program, to, out);
        return 1;
    }
    char block[512];
    long got;
    int status = 0;
    while ((got = read(in, block, sizeof block)) > 0) {
        const long put = write_fd(out, block, (size_t)got);
        if (put < 0) {
            print_error(program, to, put);
            status = 1;
            break;
        }
    }
    if (got < 0) {
        print_error(program, from, got);
        status = 1;
    }
    close(in);
    close(out);
    return status;
}

#ifndef MOVE
int main(int argc, char **argv)
{
    if (argc != 3) {
        print("usage: cp from to\n");
        return 2;
    }
    return copy_file("cp", argv[1], argv[2]);
}
#endif
