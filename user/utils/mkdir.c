/*
 * user/utils/mkdir.c - Make directories.
 */
#include "aureon.h"

int main(int argc, char **argv)
{
    if (argc == 1) {
        print("usage: mkdir directory ...\n");
        return 2;
    }
    int status = 0;
    for (int i = 1; i < argc; i++) {
        const long r = mkdir(argv[i]);
        if (r < 0) {
            print_error("mkdir", argv[i], r);
            status = 1;
        }
    }
    return status;
}
