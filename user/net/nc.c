/*
 * user/net/nc.c - Talk to a TCP server:
 *
 *   nc HOST PORT [LINE ...]
 *
 * Sends each line, ended with CR LF, and shows what comes back until the
 * other side closes or is quiet for 3 seconds.
 */
#include "aureon.h"

static int fail(const char *what, long error)
{
    print_error("nc", what, error);
    return 1;
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        print("usage: nc host port [line ...]\n");
        return 2;
    }
    const long port = parse_number(argv[2]);
    if (port < 1 || port > 65535) {
        print("nc: the port is 1 to 65535\n");
        return 2;
    }
    const long fd = connect(argv[1], (unsigned int)port);
    if (fd < 0) {
        return fail(argv[1], fd);
    }
    timeout(fd, 3000);
    for (int i = 3; i < argc; i++) {
        long sent = write_fd(fd, argv[i], strlen(argv[i]));
        if (sent >= 0) {
            sent = write_fd(fd, "\r\n", 2);
        }
        if (sent < 0) {
            return fail(argv[1], sent);
        }
    }
    unsigned long total = 0;
    char data[512];
    long got;
    while ((got = read(fd, data, sizeof data)) > 0) {
        total += (unsigned long)got;
        /* No carriage returns; what could steer the terminal as '.'. */
        size_t n = 0;
        for (long i = 0; i < got; i++) {
            const char c = data[i];
            if (c != '\r') {
                data[n++] = c == '\n' || c == '\t' || (c >= ' ' && c <= '~') ? c : '.';
            }
        }
        print_all(data, n);
    }
    close(fd);
    print("\nnc: ");
    print_number(total);
    print(" bytes received\n");
    return got == ERR_REFUSED; /* reset; quiet for 3 s is a normal end */
}
