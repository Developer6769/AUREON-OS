/*
 * user/utils/echo.c - Print the arguments, separated by spaces.
 */
#include "aureon.h"

int main(int argc, char **argv)
{
    for (int i = 1; i < argc; i++) {
        print(argv[i]);
        if (i + 1 < argc) {
            print(" ");
        }
    }
    print("\n");
    return 0;
}
