/*
 * user/utils/top.c - The threads, from /proc/threads, again every second until
 * q is pressed (or "top 1" for a single screen).
 */
#include "aureon.h"

int main(int argc, char **argv)
{
    const long rounds = argc > 1 ? parse_number(argv[1]) : -1;
    for (long round = 0; rounds < 0 || round < rounds; round++) {
        char text[2048];
        const long got = read_file("/proc/threads", text, sizeof text - 1);
        if (got < 0) {
            print_error("top", "/proc/threads", got);
            return 1;
        }
        if (rounds < 0) {
            clear_screen();
            print("top: q quits\n");
        }
        write(text, (size_t)got);
        for (int tenth = 0; tenth < 10 && (rounds < 0 || round + 1 < rounds); tenth++) {
            const int key = poll_key();
            if (key == 'q' || key == 'Q') {
                return 0;
            }
            sleep_ms(100);
        }
    }
    return 0;
}
