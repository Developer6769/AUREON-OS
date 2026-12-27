/*
 * user/utils/whoami.c - The name of the user it runs as.
 */
#include "aureon.h"

int main(void)
{
    char name[16];
    if (getuser(name) < 0) {
        return 1;
    }
    print(name);
    print("\n");
    return 0;
}
