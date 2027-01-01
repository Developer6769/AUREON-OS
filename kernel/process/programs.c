/*
 * kernel/process/programs.c - The user programs built into the kernel image. See
 * programs.h; their bytes come from programs.asm.
 */
#include "kernel/process/programs.h"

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
DECLARE(env);
DECLARE(sh);
DECLARE(init);
DECLARE(echo);
DECLARE(cat);
DECLARE(ls);
DECLARE(cp);
DECLARE(mv);
DECLARE(rm);
DECLARE(mkdir);
DECLARE(grep);
DECLARE(wc);
DECLARE(ps);
DECLARE(top);
DECLARE(memtest);
DECLARE(fetch);
DECLARE(filetest);
DECLARE(fputest);
DECLARE(waitbench);
DECLARE(sandbox);
DECLARE(chmod);
DECLARE(whoami);
DECLARE(fuzz);
DECLARE(httpd);
DECLARE(udp);
DECLARE(ping);
DECLARE(nc);
DECLARE(desk);
DECLARE(paint);
DECLARE(files);
DECLARE(notepad);
DECLARE(calculator);
DECLARE(tasks);
DECLARE(settings);
DECLARE(calendar);
DECLARE(sheets);
DECLARE(writer);
DECLARE(slides);

#define PROGRAM(name)                                                                              \
    {                                                                                              \
        #name, program_##name, program_##name##_end                                                \
    }

const struct program programs[] = {
    PROGRAM(hello),    PROGRAM(tree),    PROGRAM(worm),       PROGRAM(note),    PROGRAM(life),
    PROGRAM(starfall), PROGRAM(fault),   PROGRAM(spin),       PROGRAM(churn),   PROGRAM(spawn),
    PROGRAM(copy),     PROGRAM(env),     PROGRAM(sh),         PROGRAM(init),    PROGRAM(echo),
    PROGRAM(cat),      PROGRAM(ls),      PROGRAM(cp),         PROGRAM(mv),      PROGRAM(rm),
    PROGRAM(mkdir),    PROGRAM(grep),    PROGRAM(wc),         PROGRAM(ps),      PROGRAM(top),
    PROGRAM(memtest),  PROGRAM(fetch),   PROGRAM(filetest),   PROGRAM(fputest), PROGRAM(waitbench),
    PROGRAM(sandbox),  PROGRAM(chmod),   PROGRAM(whoami),     PROGRAM(fuzz),    PROGRAM(httpd),
    PROGRAM(udp),      PROGRAM(ping),    PROGRAM(nc),         PROGRAM(desk),    PROGRAM(paint),
    PROGRAM(files),    PROGRAM(notepad), PROGRAM(calculator), PROGRAM(tasks),   PROGRAM(settings),
    PROGRAM(calendar), PROGRAM(sheets),  PROGRAM(writer),     PROGRAM(slides),
};

const size_t program_count = sizeof programs / sizeof programs[0];
