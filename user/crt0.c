/*
 * user/crt0.c - Program start: the kernel jumps to _start with argc in RDI,
 * argv in RSI and a 16-byte aligned stack; main()'s result goes to exit().
 */
#include "aureon.h"

int main(int argc, char **argv);

__attribute__((noreturn, used)) void start_program(int argc, char **argv)
{
    exit(main(argc, argv));
}

__asm__(".global _start\n"
        "_start:\n"
        "    call start_program\n"
        "    ud2\n");
