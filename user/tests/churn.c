/*
 * user/tests/churn.c - Write a file and read it back, over and over, until
 * stopped: keeps the file system busy, so that ending it (Ctrl+C, kill)
 * is tested in the middle of file system calls.
 */
#include "aureon.h"

#define FILE "/tmp/churn"

static char data[4096];
static char back[4096];

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    for (unsigned long i = 0; i < sizeof data; i++) {
        data[i] = (char)('a' + i % 26);
    }
    for (;;) {
        const long written = write_file(FILE, data, sizeof data);
        if (written < 0 || read_file(FILE, back, sizeof back) != (long)sizeof back) {
            print("churn: ");
            print(error_name(written < 0 ? written : -1));
            print("\n");
            return 1;
        }
    }
}
