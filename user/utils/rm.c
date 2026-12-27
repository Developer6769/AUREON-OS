/*
 * user/utils/rm.c - Remove files (and empty directories).
 */
#include "aureon.h"

int main(int argc, char **argv)
{
    if (argc == 1) {
        print("usage: rm file ...\n");
        return 2;
    }
    int status = 0;
    for (int i = 1; i < argc; i++) {
        const long r = remove(argv[i]);
        if (r < 0) {
            print_error("rm", argv[i], r);
            status = 1;
        }
    }
    return status;
}
