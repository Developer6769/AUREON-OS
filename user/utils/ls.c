/*
 * user/utils/ls.c - A directory's entries, one a line ("dir/" for directories),
 * read through readdir. A file is listed as its name.
 */
#include "aureon.h"

static int list_dir(const char *path)
{
    const long dir = open(path, OPEN_DIRECTORY);
    if (dir < 0) {
        print_error("ls", path, dir);
        return 1;
    }
    char name[NAME_SIZE];
    long got;
    while ((got = readdir(dir, name, sizeof name)) > 0) {
        print(name);
        print("\n");
    }
    close(dir);
    if (got < 0) {
        print_error("ls", path, got);
        return 1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 1) {
        return list_dir(".");
    }
    int status = 0;
    for (int i = 1; i < argc; i++) {
        struct file_stat info;
        if (stat(argv[i], &info) == 0 && !info.directory) {
            print(argv[i]);
            print("\n");
            continue;
        }
        if (argc > 2) {
            print(argv[i]);
            print(":\n");
        }
        status |= list_dir(argv[i]);
    }
    return status;
}
