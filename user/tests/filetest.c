/*
 * user/tests/filetest.c - Open-file descriptions: descriptors made by dup() and a
 * child's standard input share one offset with the original; closing one
 * leaves the other working. An open file stays the one that was opened when
 * its name is removed and given to another. Prints a line for each: what
 * passed, or the first check that failed. "filetest disk": the second, on the
 * disk.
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

/* Remove `path` while it is open, and put another file there. What is open
 * must never reach that one: in memory it is still the old file; on the disk
 * (`kept` 0) it is not found. NULL, or the check that failed. */
static const char *check_removed(const char *path, int kept)
{
    char text[8] = {0};
    if (write_file(path, "old", 3) != 3) {
        return "cannot write the file";
    }
    const long reader = open(path, OPEN_READ), writer = open(path, OPEN_APPEND);
    if (reader < 0 || writer < 0 || remove(path) != 0) {
        return "open twice and remove";
    }
    if (write_fd(writer, "er", 2) != (kept ? 2 : ERR_NOT_FOUND)) {
        return "adding to a removed file";
    }
    struct file_stat st;
    if (stat(path, &st) != ERR_NOT_FOUND) {
        return "writing to a removed file made it again";
    }
    if (write_file(path, "new", 3) != 3 || read_file(path, text, sizeof text) != 3) {
        return "cannot make the second file";
    }
    if (write_fd(writer, "!", 1) != (kept ? 1 : ERR_NOT_FOUND) ||
        write_at(writer, "O", 1) != (kept ? 1 : ERR_NOT_FOUND)) {
        return "writing to a removed file after another took its name";
    }
    if (read(reader, text, sizeof text) != (kept ? 6 : ERR_NOT_FOUND) ||
        (kept && (text[0] != 'O' || text[4] != 'r' || text[5] != '!'))) {
        return "reading a removed file after another took its name";
    }
    if (read_file(path, text, sizeof text) != 3 || text[0] != 'n' || text[2] != 'w') {
        return "the second file changed through the first one";
    }
    return close(reader) == 0 && close(writer) == 0 && remove(path) == 0 ? NULL : "close";
}

int main(int argc, char **argv)
{
    if (argc > 1 && argv[1][0] == 'd') {
        const char *wrong = check_removed("/disk/filetest", 0);
        if (wrong != NULL) {
            return failed(wrong);
        }
        print("filetest: on the disk, a removed file is never the next one of its name\n");
        return 0;
    }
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
    const char *wrong = check_removed(PATH, 1);
    if (wrong != NULL) {
        return failed(wrong);
    }
    print("filetest: a removed file stays itself while it is open\n");
    return 0;
}
