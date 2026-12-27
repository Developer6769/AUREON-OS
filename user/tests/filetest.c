/*
 * user/tests/filetest.c - Open-file descriptions: descriptors made by dup() and a
 * child's standard input share one offset with the original; closing one
 * leaves the other working. Prints one line: what passed, or the first
 * check that failed.
 */
#include "aureon.h"

#define PATH "/tmp/filetest"

static int failed(const char *what)
{
    print("filetest: FAILED: ");
    print(what);
    print("\n");
    return 1;
}

static int next_is(long fd, char expected)
{
    char c = 0;
    return read(fd, &c, 1) == 1 && c == expected;
}

int main(int argc, char **argv)
{
    (void)argv;
    if (argc > 1) { /* the child: two bytes of its standard input */
        char two[2] = {0, 0};
        return read_in(two, 2) == 2 && two[0] == 'b' && two[1] == 'c' ? 0 : 1;
    }
    if (write_file(PATH, "abcdef", 6) != 6) {
        return failed("cannot write " PATH);
    }
    long fd = open(PATH, OPEN_READ);
    if (fd < 0 || !next_is(fd, 'a')) {
        return failed("open and read");
    }
    const long copy = dup(fd);
    if (copy < 0 || !next_is(copy, 'b')) {
        return failed("dup does not share the offset");
    }
    if (seek(copy, 4) != 4 || !next_is(fd, 'e')) {
        return failed("seek through dup does not move the original");
    }
    if (close(fd) != 0 || !next_is(copy, 'f')) {
        return failed("closing the original broke the copy");
    }
    char rest;
    if (read(copy, &rest, 1) != 0 || close(copy) != 0 || read(copy, &rest, 1) >= 0) {
        return failed("end of file, or reading a closed descriptor");
    }
    /* A child reads "bc" through its standard input, this file: the
     * parent's next read then gets 'd'. */
    fd = open(PATH, OPEN_READ);
    if (fd < 0 || !next_is(fd, 'a')) {
        return failed("reopen");
    }
    char *const args[] = {"filetest", "child", NULL};
    const struct spawn_io io = {NULL, fd, -1};
    const long child = spawn_io("/bin/filetest", args, &io);
    if (child < 0 || wait_program(child) != 0) {
        return failed("the child did not read where the parent stopped");
    }
    if (!next_is(fd, 'd')) {
        return failed("the parent did not go on after the child's reads");
    }
    close(fd);
    remove(PATH);
    print("filetest: dup and a child share one offset; close leaves the other open\n");
    return 0;
}
