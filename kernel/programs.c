/*
 * kernel/programs.c - The user programs built into the kernel image. See
 * programs.h; their bytes come from programs.asm.
 */
#include "kernel/programs.h"

#include <stddef.h>
#include <stdint.h>

#define DECLARE(name) extern const uint8_t program_##name[], program_##name##_end[]

DECLARE(hello);
DECLARE(tree);
DECLARE(worm);
DECLARE(note);
DECLARE(life);
DECLARE(starfall);
DECLARE(fault);
DECLARE(spin);
DECLARE(churn);
DECLARE(spawn);
DECLARE(copy);

#define PROGRAM(name)                                                                              \
    {                                                                                              \
        #name, program_##name, program_##name##_end                                                \
    }

const struct program programs[] = {
    PROGRAM(hello), PROGRAM(tree), PROGRAM(worm),  PROGRAM(note),  PROGRAM(life), PROGRAM(starfall),
    PROGRAM(fault), PROGRAM(spin), PROGRAM(churn), PROGRAM(spawn), PROGRAM(copy),
};

const size_t program_count = sizeof programs / sizeof programs[0];
