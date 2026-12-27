/*
 * user/utils/env.c - The environment a program was started with: every
 * "NAME=value" string, or with names, each one's value.
 */
#include "aureon.h"

int main(int argc, char **argv)
{
    if (argc == 1) {
        for (char **e = environ; *e != NULL; e++) {
            print(*e);
            print("\n");
        }
        return 0;
    }
    int status = 0;
    for (int i = 1; i < argc; i++) {
        const char *value = getenv(argv[i]);
        if (value == NULL) {
            print("env: ");
            print(argv[i]);
            print(" is not set\n");
            status = 1;
        } else {
            print(value);
            print("\n");
        }
    }
    return status;
}
