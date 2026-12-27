/*
 * user/utils/wc.c - Lines, words and bytes of standard input or of files.
 */
#include "aureon.h"

static void column(unsigned long n)
{
    char digits[21];
    size_t at = sizeof digits;
    do {
        digits[--at] = (char)('0' + n % 10);
        n /= 10;
    } while (n != 0);
    for (size_t pad = sizeof digits - at; pad < 8; pad++) {
        print(" ");
    }
    write(digits + at, sizeof digits - at);
}

static int count(long fd, const char *name)
{
    unsigned long lines = 0, words = 0, bytes = 0;
    int in_word = 0;
    char block[512];
    long got;
    while ((got = fd < 0 ? read_in(block, sizeof block) : read(fd, block, sizeof block)) > 0) {
        for (long i = 0; i < got; i++) {
            const char c = block[i];
            bytes++;
            lines += c == '\n';
            const int space = c == ' ' || c == '\n' || c == '\t' || c == '\r';
            words += !space && !in_word;
            in_word = !space;
        }
    }
    if (got < 0) {
        print_error("wc", name, got);
        return 1;
    }
    column(lines);
    column(words);
    column(bytes);
    if (fd >= 0) {
        print(" ");
        print(name);
    }
    print("\n");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 1) {
        return count(-1, "standard input");
    }
    int status = 0;
    for (int i = 1; i < argc; i++) {
        const long fd = open(argv[i], OPEN_READ);
        if (fd < 0) {
            print_error("wc", argv[i], fd);
            status = 1;
            continue;
        }
        status |= count(fd, argv[i]);
        close(fd);
    }
    return status;
}
