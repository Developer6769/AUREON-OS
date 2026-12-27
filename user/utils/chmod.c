/*
 * user/utils/chmod.c - Set files' permission bits: chmod 600 file ...
 */
#include "aureon.h"

int main(int argc, char **argv)
{
    unsigned long mode = 0;
    size_t digits = 0;
    if (argc > 2) {
        for (; argv[1][digits] >= '0' && argv[1][digits] <= '7' && digits < 5; digits++) {
            mode = mode * 8 + (unsigned long)(argv[1][digits] - '0');
        }
    }
    if (argc < 3 || digits < 3 || digits > 4 || argv[1][digits] != '\0') {
        print("usage: chmod 644 file ...\n");
        return 2;
    }
    int status = 0;
    for (int i = 2; i < argc; i++) {
        const long r = chmod(argv[i], mode);
        if (r < 0) {
            print_error("chmod", argv[i], r);
            status = 1;
        }
    }
    return status;
}
