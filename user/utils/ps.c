/*
 * user/utils/ps.c - The threads, from /proc/threads.
 */
#include "aureon.h"

int main(void)
{
    char text[2048];
    const long got = read_file("/proc/threads", text, sizeof text - 1);
    if (got < 0) {
        print_error("ps", "/proc/threads", got);
        return 1;
    }
    write(text, (size_t)got);
    return 0;
}
