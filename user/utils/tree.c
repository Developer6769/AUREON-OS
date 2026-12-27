/*
 * user/utils/tree.c - List a directory and everything under it, through the file
 * system calls: tree [path].
 */
#include "aureon.h"

#define MAX_DEPTH 8
#define LISTING   4096
#define PATH_MAX  256

static char listings[MAX_DEPTH][LISTING];
static unsigned long directories, files;

/* `path` + "/" + `name` into `out`; false if it does not fit. */
static int join(char *out, const char *path, const char *name, size_t name_length)
{
    size_t n = 0;
    for (const char *c = path; *c != '\0'; c++) {
        if (n + 1 >= PATH_MAX) {
            return 0;
        }
        out[n++] = *c;
    }
    if (n == 0 || out[n - 1] != '/') {
        out[n++] = '/';
    }
    if (n + name_length + 1 > PATH_MAX) {
        return 0;
    }
    for (size_t i = 0; i < name_length; i++) {
        out[n++] = name[i];
    }
    out[n] = '\0';
    return 1;
}

static void indent(int depth)
{
    for (int i = 0; i <= depth; i++) {
        print("  ");
    }
}

static void walk(const char *path, int depth)
{
    char *listing = listings[depth];
    const long size = list(path, listing, LISTING);
    if (size < 0) {
        indent(depth);
        print("(");
        print(error_name(size));
        print(")\n");
        return;
    }
    for (long start = 0; start < size;) {
        long end = start;
        while (end < size && listing[end] != '\n') {
            end++;
        }
        const size_t length = (size_t)(end - start);
        const int directory = length > 0 && listing[end - 1] == '/';
        indent(depth);
        write(listing + start, length);
        print("\n");
        if (directory) {
            directories++;
            char inner[PATH_MAX];
            if (depth + 1 < MAX_DEPTH && join(inner, path, listing + start, length - 1)) {
                walk(inner, depth + 1);
            }
        } else {
            files++;
        }
        start = end + 1;
    }
}

int main(int argc, char **argv)
{
    const char *path = argc > 1 ? argv[1] : ".";
    print(path);
    print("\n");
    walk(path, 0);
    print_number(directories);
    print(directories == 1 ? " directory, " : " directories, ");
    print_number(files);
    print(files == 1 ? " file\n" : " files\n");
    return 0;
}
