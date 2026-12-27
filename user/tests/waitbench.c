/*
 * user/tests/waitbench.c - How long waiting takes: a byte sent back and forth
 * through two pipes between this program and a child (a round trip is two
 * hand-offs), and a child started and waited for. Prints one line with the
 * average of each, in microseconds (docs/smp/SCHEDULER_BENCHMARKS.md).
 *
 * time_ms() counts timer ticks (10 ms), so each average is over many rounds.
 */
#include "aureon.h"

#define ROUND_TRIPS 200
#define WAITS       50

static int failed(const char *what)
{
    print("waitbench: FAILED: ");
    print(what);
    print("\n");
    return 1;
}

int main(int argc, char **argv)
{
    if (argc > 1 && argv[1][0] == 'q') { /* "quit": started to be waited for */
        return 0;
    }
    if (argc > 1) { /* "echo": each byte of standard input back on standard output */
        char c;
        while (read_in(&c, 1) == 1) {
            write(&c, 1);
        }
        return 0;
    }
    long to_child[2], from_child[2];
    if (pipe(to_child) != 0 || pipe(from_child) != 0) {
        return failed("pipe");
    }
    char *const echo_args[] = {"waitbench", "echo", NULL};
    const struct spawn_io io = {NULL, to_child[0], from_child[1]};
    const long echo = spawn_io("/bin/waitbench", echo_args, &io);
    if (echo < 0) {
        return failed("cannot start the echo child");
    }
    close(to_child[0]);
    close(from_child[1]);
    unsigned long start = time_ms();
    for (int i = 0; i < ROUND_TRIPS; i++) {
        char c = (char)('a' + i % 26), back = 0;
        if (write_fd(to_child[1], &c, 1) != 1 || read(from_child[0], &back, 1) != 1 || back != c) {
            return failed("a byte did not come back");
        }
    }
    const unsigned long pipe_ms = time_ms() - start;
    close(to_child[1]); /* the child reads its end and leaves */
    if (wait_program(echo) != 0) {
        return failed("the echo child");
    }
    close(from_child[0]);
    char *const exit_args[] = {"waitbench", "quit", NULL};
    start = time_ms();
    for (int i = 0; i < WAITS; i++) {
        const long child = spawn_program("/bin/waitbench", exit_args);
        if (child < 0 || wait_program(child) != 0) {
            return failed("start and wait");
        }
    }
    const unsigned long wait_ms = time_ms() - start;
    print("waitbench: pipe round trip ");
    print_number(pipe_ms * 1000 / ROUND_TRIPS);
    print(" us, start and wait ");
    print_number(wait_ms * 1000 / WAITS);
    print(" us (averages of 200 and 50)\n");
    return 0;
}
