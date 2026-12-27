/*
 * user/utils/grep.c - Lines that contain a text: grep text [file ...]; with no
 * file, standard input. Status 0 if any line matched, 1 if none, 2 on an
 * error.
 */
#include "aureon.h"

#define LINE_MAX 512

static int matched;

/* Feed bytes; print each whole line that holds `text`. */
static void scan(const char *text, char *line, size_t *n, const char *bytes, long count,
                 const char *prefix)
{
    for (long i = 0; i < count; i++) {
        const char c = bytes[i];
        if (c != '\n' && *n + 1 < LINE_MAX) {
            line[(*n)++] = c;
            continue;
        }
        if (c != '\n') {
            continue; /* too long: the rest is dropped */
        }
        line[*n] = '\0';
        if (contains(line, text)) {
            matched = 1;
            if (prefix != NULL) {
                print(prefix);
                print(":");
            }
            print(line);
            print("\n");
        }
        *n = 0;
    }
}

static int grep(const char *text, long fd, const char *name, const char *prefix)
{
    static char line[LINE_MAX];
    size_t n = 0;
    char block[512];
    long got;
    while ((got = fd < 0 ? read_in(block, sizeof block) : read(fd, block, sizeof block)) > 0) {
        scan(text, line, &n, block, got, prefix);
    }
    if (n > 0) {
        scan(text, line, &n, "\n", 1, prefix); /* a last line without '\n' */
    }
    if (got < 0) {
        print_error("grep", name, got);
        return 2;
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        print("usage: grep text [file ...]\n");
        return 2;
    }
    if (argc == 2) {
        const int error = grep(argv[1], -1, "standard input", NULL);
        return error != 0 ? error : !matched;
    }
    int error = 0;
    for (int i = 2; i < argc; i++) {
        const long fd = open(argv[i], OPEN_READ);
        if (fd < 0) {
            print_error("grep", argv[i], fd);
            error = 2;
            continue;
        }
        error |= grep(argv[1], fd, argv[i], argc > 3 ? argv[i] : NULL);
        close(fd);
    }
    return error != 0 ? 2 : !matched;
}
