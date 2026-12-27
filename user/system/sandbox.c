/*
 * user/system/sandbox.c - Run a program that may not change files, use the network,
 * start other programs or take the screen: sandbox [-w] [-n] [-s] program [args ...]. Each
 * option leaves it one of those rights: -w files, -n network, -s programs. It
 * still reads files, and writes to its standard output, wherever that goes.
 * The kernel enforces it (SYS_RESTRICT), also on whatever the program starts.
 */
#include "aureon.h"

#define PATH_MAX 256

int main(int argc, char **argv)
{
    unsigned long denied = DENY_WRITE | DENY_NETWORK | DENY_SPAWN | DENY_SCREEN;
    int at = 1;
    for (; at < argc && argv[at][0] == '-'; at++) {
        const char option = argv[at][1];
        const unsigned long right = option == 'w'   ? DENY_WRITE
                                    : option == 'n' ? DENY_NETWORK
                                    : option == 's' ? DENY_SPAWN
                                                    : 0;
        if (right == 0 || argv[at][2] != '\0') {
            at = argc; /* the usage */
            break;
        }
        denied &= ~right;
    }
    if (at >= argc) {
        print("usage: sandbox [-w] [-n] [-s] program [args ...]\n"
              "  -w may change files, -n may use the network, -s may start programs\n");
        return 2;
    }
    const char *name = argv[at];
    char path[PATH_MAX];
    size_t n = 0;
    int has_slash = 0;
    for (const char *c = name; *c != '\0'; c++) {
        has_slash |= *c == '/';
    }
    for (const char *c = has_slash ? "" : "/bin/"; *c != '\0'; c++) {
        path[n++] = *c;
    }
    for (const char *c = name; *c != '\0' && n + 1 < PATH_MAX; c++) {
        path[n++] = *c;
    }
    path[n] = '\0';
    const long restricted = restrict_rights(0, denied);
    const long id = restricted < 0 ? restricted : spawn_program(path, argv + at);
    const long status = id < 0 ? id : wait_program(id);
    if (status < 0) {
        print_error("sandbox", name, status);
        return 1;
    }
    return (int)status;
}
