/*
 * user/tests/spin.c - Busy for a while, printing a mark now and then: shows the
 * scheduler preempting a program that never gives up the CPU.
 */
#include "aureon.h"

int main(int argc, char **argv)
{
    /* Rounds of 200 ms: 5, or as many as the argument says. */
    unsigned long rounds = 0;
    for (const char *c = argc > 1 ? argv[1] : "5"; *c >= '0' && *c <= '9'; c++) {
        rounds = rounds * 10 + (unsigned long)(*c - '0');
    }
    for (unsigned long round = 0; round < rounds; round++) {
        const unsigned long until = time_ms() + 200;
        while (time_ms() < until) {
        }
        print_char('*');
    }
    print(" spin done\n");
    return 0;
}
