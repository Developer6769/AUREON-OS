/*
 * kernel/process/programs.h - The user programs built into the kernel image.
 */
#ifndef AUREON_KERNEL_PROGRAMS_H
#define AUREON_KERNEL_PROGRAMS_H

#include <stddef.h>
#include <stdint.h>

struct program {
    const char *name;
    const uint8_t *start; /* an ELF executable */
    const uint8_t *end;
};

extern const struct program programs[];
extern const size_t program_count;

#endif /* AUREON_KERNEL_PROGRAMS_H */
