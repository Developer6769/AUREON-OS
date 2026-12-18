/*
 * user/spawn.c - Run a program as a child and report how it ended, through
 * the spawn and wait system calls: spawn program [args ...]. A name without
 * a '/' is looked for in /bin.
 */
#include "aureon.h"

#define PATH_MAX 256

static int report(const char *what, long error)
{
    print("spawn: ");
    print(what);
    print(": ");
    print(error_name(error));
    print("\n");
    return 1;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        print("usage: spawn program [args ...]\n");
        return 2;
    }
    const char *name = argv[1];
    char path[PATH_MAX];
    size_t n = 0;
    int has_slash = 0;
    for (const char *c = name; *c != '\0'; c++) {
        has_slash |= *c == '/';
    }
    const char *prefix = has_slash ? "" : "/bin/";
    for (const char *c = prefix; *c != '\0'; c++) {
        path[n++] = *c;
    }
    for (const char *c = name; *c != '\0' && n + 1 < PATH_MAX; c++) {
        path[n++] = *c;
    }
    path[n] = '\0';

    const long id = spawn_program(path, argv + 1); /* argv ends with NULL */
    if (id < 0) {
        return report(name, id);
    }
    const long status = wait_program(id);
    if (status < 0) {
        return report("wait", status);
    }
    /* A second wait for the same child: its status was collected. */
    const long again = wait_program(id);
    print("spawn: ");
    print(name);
    print(" exited with status ");
    print_number((unsigned long)status);
    print(again == ERR_NOT_CHILD ? "\n" : " (but could be waited for twice)\n");
    return 0;
}
