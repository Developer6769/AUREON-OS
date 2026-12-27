/*
 * user/net/ping.c - Send ICMP echo requests, one a second:
 *
 *   ping HOST [COUNT]    4 if not given, at most 100
 *
 * The status is 0 if any reply came.
 */
#include "aureon.h"

int main(int argc, char **argv)
{
    if (argc != 2 && argc != 3) {
        print("usage: ping host [count]\n");
        return 2;
    }
    const long count = argc == 3 ? parse_number(argv[2]) : 4;
    if (count < 1 || count > 100) {
        print("ping: the count must be 1 to 100\n");
        return 2;
    }
    const long address = lookup(argv[1]);
    if (address == ERR_NETWORK) {
        print("ping: ");
        print(argv[1]);
        print(": no such host\n");
        return 1;
    }
    if (address < 0) {
        print_error("ping", argv[1], address);
        return 1;
    }
    unsigned long received = 0;
    for (long i = 1; i <= count; i++) {
        const unsigned long started = time_ms();
        struct echo e = {(unsigned long)address, (unsigned long)i, 2000, 0, 0};
        if (ping(&e) == 0) {
            received++;
            print("reply from ");
            print_address(e.address);
            print(": seq=");
            print_number((unsigned long)i);
            print(" ttl=");
            print_number(e.ttl);
            print(" time=");
            print_number(e.rtt_ms);
            print(" ms\n");
        } else {
            print("no reply: seq=");
            print_number((unsigned long)i);
            print("\n");
        }
        const unsigned long took = time_ms() - started;
        if (i < count && took < 1000) {
            sleep_ms(1000 - took);
        }
    }
    print_number((unsigned long)count);
    print(" sent, ");
    print_number(received);
    print(" received\n");
    return received == 0;
}
