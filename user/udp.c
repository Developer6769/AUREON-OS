/*
 * user/udp.c - Send and show UDP datagrams.
 *
 *   udp send HOST PORT TEXT...    one datagram, and the reply if one comes
 *   udp listen PORT [SECONDS]     what comes to the port (10 s if not given)
 */
#include "aureon.h"

static char data[UDP_MAX];

/* "10.0.2.2:53: text": what could steer the terminal is shown as '.'. */
static void show(const struct datagram *d, long size)
{
    for (int shift = 24; shift >= 0; shift -= 8) {
        print_number(d->address >> shift & 255);
        print(shift > 0 ? "." : ":");
    }
    print_number(d->port);
    print(": ");
    for (long i = 0; i < size; i++) {
        if ((data[i] < ' ' || data[i] > '~') && data[i] != '\n' && data[i] != '\t') {
            data[i] = '.';
        }
    }
    print_all(data, (size_t)size);
    print("\n");
}

static int send_text(int argc, char **argv)
{
    const long port = parse_number(argv[3]);
    if (port < 1 || port > 65535) {
        print("udp: the port is 1 to 65535\n");
        return 2;
    }
    const long address = lookup(argv[2]);
    if (address < 0) {
        print_error("udp", argv[2], address);
        return 1;
    }
    size_t size = 0;
    for (int i = 4; i < argc; i++) {
        size += copy_string(data + size, argv[i], sizeof data - size);
        if (size + 1 >= sizeof data) {
            print("udp: the text is too long\n");
            return 1;
        }
        if (i + 1 < argc) {
            data[size++] = ' ';
        }
    }
    const long fd = udp_open(0);
    if (fd < 0) {
        print_error("udp", "cannot open a port", fd);
        return 1;
    }
    struct datagram d = {(unsigned long)address, (unsigned long)port, data, size, 0};
    const long sent = udp_send(fd, &d);
    if (sent < 0) {
        print_error("udp", argv[2], sent);
        return 1;
    }
    print("sent ");
    print_number((unsigned long)sent);
    print(sent == 1 ? " byte\n" : " bytes\n");
    d.size = sizeof data;
    d.timeout_ms = 2000;
    const long got = udp_receive(fd, &d);
    if (got >= 0) {
        print("reply from ");
        show(&d, got);
    }
    return 0;
}

static int listen_on(long port, long seconds)
{
    const long fd = port < 1 ? ERR_ARGUMENTS : udp_open((unsigned int)port);
    if (fd < 0) {
        print_error("udp", "cannot listen", fd);
        return 1;
    }
    print("listening on UDP port ");
    print_number((unsigned long)port);
    print("...\n");
    const unsigned long until = time_ms() + (unsigned long)seconds * 1000;
    unsigned long count = 0;
    for (unsigned long now; (now = time_ms()) < until;) {
        struct datagram d = {0, 0, data, sizeof data, until - now};
        const long got = udp_receive(fd, &d);
        if (got >= 0) {
            count++;
            show(&d, got);
        }
    }
    print_number(count);
    print(count == 1 ? " datagram\n" : " datagrams\n");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc >= 5 && strcmp(argv[1], "send") == 0) {
        return send_text(argc, argv);
    }
    const long seconds = argc == 4 ? parse_number(argv[3]) : 10;
    if ((argc == 3 || argc == 4) && strcmp(argv[1], "listen") == 0 && seconds >= 0) {
        return listen_on(parse_number(argv[2]), seconds);
    }
    print("usage: udp send host port text...\n       udp listen port [seconds]\n");
    return 2;
}
