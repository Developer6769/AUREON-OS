/*
 * user/lib/crt0.c - Program start: the kernel jumps to _start with argc in RDI,
 * argv in RSI and a 16-byte aligned stack; the environment ("NAME=value"
 * strings) follows argv's NULL. main()'s result goes to exit().
 */
#include "aureon.h"

int main(int argc, char **argv);

char **environ;

/* The program runs at a random address: add it to every pointer that the
 * linker listed. Nothing before this may use such a pointer; hidden symbols
 * are reached from the code's own address, without one. */
#pragma GCC visibility push(hidden)
extern const char __image_start[]; /* linked at 0x1000 (user.ld) */
extern const struct relocation {
    unsigned long offset, type, addend;
} __rela_start[], __rela_end[];
#pragma GCC visibility pop
#define RELATIVE 8 /* R_X86_64_RELATIVE, the only kind in these programs */

static void relocate(void)
{
    const unsigned long base = (unsigned long)__image_start - 0x1000;
    for (const struct relocation *r = __rela_start; r < __rela_end; r++) {
        if (r->type != RELATIVE) {
            exit(127);
        }
        *(unsigned long *)(base + r->offset) = base + r->addend;
    }
}

__attribute__((noreturn, used)) void start_program(int argc, char **argv)
{
    relocate();
    environ = argv + argc + 1;
    exit(main(argc, argv));
}

__asm__(".global _start\n"
        "_start:\n"
        "    call start_program\n"
        "    ud2\n");

/* The compiler calls these for large variables, and there is no C library. */
void *memset(void *to, int value, size_t size);
void *memcpy(void *restrict to, const void *restrict from, size_t size);

void *memset(void *to, int value, size_t size)
{
    for (size_t i = 0; i < size; i++) {
        ((unsigned char *)to)[i] = (unsigned char)value;
    }
    return to;
}

void *memcpy(void *restrict to, const void *restrict from, size_t size)
{
    for (size_t i = 0; i < size; i++) {
        ((unsigned char *)to)[i] = ((const unsigned char *)from)[i];
    }
    return to;
}
