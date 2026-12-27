# user/

The programs that run in ring 3. Each `<name>.c` is one program, built into
the kernel image and found in `/bin` (`init` in `/sbin`).

| Files | What they are |
|-------|---------------|
| `aureon.h`, `crt0.c`, `window.h` | The library: system calls and helpers, the start of every program, windows in `desk` |
| `init.c`, `sh.c`, `desk.c` | The first program, the shell, the window system |
| `fault.c`, `memtest.c`, `fuzz.c`, `churn.c` | Tests of the kernel, run by `make test` |
| the others | Utilities and games |

To add a program: write `user/<name>.c`, then add the name to `USER_PROGRAMS`
in the `Makefile`, to `kernel/process/programs.asm` and to
`kernel/process/programs.c`. The calls are described in
[docs/SYSCALL_ABI.md](../docs/SYSCALL_ABI.md).
