# user/

The programs that run in ring 3. Each `<folder>/<name>.c` is one program, built
into the kernel image and found in `/bin` (`init` in `/sbin`).

| Path | Contents |
|------|----------|
| `lib/` | The library: `aureon.h` (system calls and helpers), `crt0.c` (the start of every program), `window.h` (windows in `desk`), `canvas.h` (drawing in memory: smooth text, round corners, shadows), `icons.h`, `user.ld` (the layout in memory) |
| `system/` | `init` (the first program), `sh` (the shell), `desk` (the window system), `sandbox` (runs a program with fewer rights) |
| `apps/` | Applications with a window in `desk`: `files`, `notepad`, `calculator`, `tasks`, `settings`, `calendar`, `sheets`, `writer`, `slides`. They share `lib/app.h`: buttons, lists, text fields and questions |
| `utils/` | Files, text, processes, and drawing: `cat`, `ls`, `grep`, `top`, `paint` and the like |
| `net/` | `fetch`, `httpd`, `nc`, `ping`, `udp` |
| `games/` | `life`, `starfall`, `worm` |
| `tests/` | Programs that test, measure or show off the kernel |

To add a program: write `<folder>/<name>.c`, with a name no other folder has,
then add the name to `USER_PROGRAMS` in the `Makefile`, to
`kernel/process/programs.asm` and to `kernel/process/programs.c`. The calls are
described in
[docs/SYSCALL_ABI.md](../docs/SYSCALL_ABI.md).
