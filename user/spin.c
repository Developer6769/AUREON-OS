/*
 * user/spin.c - Busy for a while, printing a mark now and then: shows the
 * scheduler preempting a program that never gives up the CPU.
 */
#include "aureon.h"

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    for (int round = 0; round < 5; round++) {
        const unsigned long until = time_ms() + 200;
        while (time_ms() < until) {
        }
        print_char('*');
    }
    print(" spin done\n");
    return 0;
}
