/*
 * user/tests/fputest.c - FPU and SSE registers belong to each program: the
 * kernel saves and restores them at every thread switch. Two copies (this
 * program and a child) keep different values in XMM0-XMM15, MXCSR and the
 * x87 control word while they yield to each other many times, and check
 * that nothing changed. Prints one line.
 *
 * Built with -mno-sse like every program, so the registers are only used
 * here, by inline assembly the compiler never touches.
 */
#include "aureon.h"

#define ROUNDS 2000

/* Load all sixteen XMM registers from `in`; MXCSR and the x87 control word
 * from `control`. */
static void load(const unsigned char in[256], const unsigned int control[2])
{
    __asm__ volatile("movdqu 0(%0), %%xmm0\n movdqu 16(%0), %%xmm1\n"
                     "movdqu 32(%0), %%xmm2\n movdqu 48(%0), %%xmm3\n"
                     "movdqu 64(%0), %%xmm4\n movdqu 80(%0), %%xmm5\n"
                     "movdqu 96(%0), %%xmm6\n movdqu 112(%0), %%xmm7\n"
                     "movdqu 128(%0), %%xmm8\n movdqu 144(%0), %%xmm9\n"
                     "movdqu 160(%0), %%xmm10\n movdqu 176(%0), %%xmm11\n"
                     "movdqu 192(%0), %%xmm12\n movdqu 208(%0), %%xmm13\n"
                     "movdqu 224(%0), %%xmm14\n movdqu 240(%0), %%xmm15\n"
                     "ldmxcsr 0(%1)\n fldcw 4(%1)"
                     :
                     : "r"(in), "r"(control)
                     : "memory");
}

static void store(unsigned char out[256], unsigned int control[2])
{
    __asm__ volatile("movdqu %%xmm0, 0(%0)\n movdqu %%xmm1, 16(%0)\n"
                     "movdqu %%xmm2, 32(%0)\n movdqu %%xmm3, 48(%0)\n"
                     "movdqu %%xmm4, 64(%0)\n movdqu %%xmm5, 80(%0)\n"
                     "movdqu %%xmm6, 96(%0)\n movdqu %%xmm7, 112(%0)\n"
                     "movdqu %%xmm8, 128(%0)\n movdqu %%xmm9, 144(%0)\n"
                     "movdqu %%xmm10, 160(%0)\n movdqu %%xmm11, 176(%0)\n"
                     "movdqu %%xmm12, 192(%0)\n movdqu %%xmm13, 208(%0)\n"
                     "movdqu %%xmm14, 224(%0)\n movdqu %%xmm15, 240(%0)\n"
                     "stmxcsr 0(%1)\n fnstcw 4(%1)"
                     :
                     : "r"(out), "r"(control)
                     : "memory");
}

/* Fill the registers with values derived from `seed`, then yield ROUNDS
 * times, checking after each that they are unchanged. 0 if they always were. */
static int hold(unsigned char seed)
{
    unsigned char want[256], got[256];
    for (int i = 0; i < 256; i++) {
        want[i] = (unsigned char)(seed + i * 7);
    }
    /* Round toward zero (MXCSR bits 13-14), a different x87 precision per copy. */
    unsigned int control[2] = {0x1f80u | (seed & 1 ? 0x6000u : 0x2000u),
                               seed & 1 ? 0x037fu : 0x027fu};
    unsigned int now[2];
    load(want, control);
    for (int round = 0; round < ROUNDS; round++) {
        yield();
        store(got, now);
        for (int i = 0; i < 256; i++) {
            if (got[i] != want[i]) {
                return 1;
            }
        }
        if ((now[0] & 0xffffu) != control[0] || (now[1] & 0xffffu) != control[1]) {
            return 1;
        }
    }
    return 0;
}

int main(int argc, char **argv)
{
    (void)argv;
    if (argc > 1) {
        return hold(0x5a);
    }
    char *const args[] = {"fputest", "child", NULL};
    const long child = spawn_program("/bin/fputest", args);
    if (child <= 0) {
        print("fputest: FAILED: cannot start the child\n");
        return 1;
    }
    const int mine = hold(0x13);
    const long theirs = wait_program(child);
    if (mine != 0 || theirs != 0) {
        print("fputest: FAILED: a program's FPU or SSE registers changed while it was switched "
              "out\n");
        return 1;
    }
    print("fputest: SSE and x87 registers kept across 2000 switches, two programs\n");
    return 0;
}
