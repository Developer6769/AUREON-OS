/*
 * user/utils/cat.c - Files one after another to standard output; with none,
 * standard input.
 */
#include "aureon.h"

static int pass(long fd, const char *name)
{
    char block[512];
    long got;
    while ((got = fd < 0 ? read_in(block, sizeof block) : read(fd, block, sizeof block)) > 0) {
        if (write(block, (size_t)got) < 0) {
            return 1; /* the reader is gone */
        }
    }
    if (got < 0) {
        print_error("cat", name, got);
        return 1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 1) {
        return pass(-1, "standard input");
    }
    int status = 0;
    for (int i = 1; i < argc; i++) {
        const long fd = open(argv[i], OPEN_READ);
        if (fd < 0) {
            print_error("cat", argv[i], fd);
            status = 1;
            continue;
        }
        status |= pass(fd, argv[i]);
        close(fd);
    }
    return status;
}
