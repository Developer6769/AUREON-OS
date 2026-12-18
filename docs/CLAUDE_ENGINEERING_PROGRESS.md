# Engineering progress

A running log of the engineering mission: what was done, how it was
tested, and what comes next. The audit and the plan are in
[ROADMAP.md](ROADMAP.md); what exists is in [ARCHITECTURE.md](ARCHITECTURE.md).

Branch: `engineering-mission` on `origin`
(https://github.com/Developer6769/AUREON-OS/tree/engineering-mission).

## How to test

Builds and tests run in WSL (Ubuntu 24.04, clang 18):

```
make check-format && make unit-test && make      # ~20 s
make test-faults                                 # 21 cases, ~4.5 min
make test                                        # one long boot session, 10-20 min
```

## Milestones

| # | Milestone | Commit | Tests run | Result |
|---|---|---|---|---|
| 1 | `read_file` reads only what is asked (F1) | `0357f90` | check-format, unit-test, build, `make test` | pass, 754 lines |
| 2 | Kernel stack protector (F8) | `363c1ca` | build, `make test-faults`, `make test` | pass, 21 fault cases, 754 lines |
| 3 | Process table: exit status until collected (F5), per-program working directory (F2); `spawn` and `wait` system calls; `docs/SYSCALL_ABI.md` | `87923c0` | check-format, build, `make test` | pass, 772 lines |
| 4 | MADT parser (`lib/madt.c`), unit test with a fuzz loop; boot log of CPUs and I/O APICs; `0x0x` in ACPI's hex output fixed | `c9bd5d5` | unit-test (madt: 20074 checks), `make test` | pass |
| 5 | Ended threads freed whenever a thread sleeps (F7) | `8d8bde6` | `make test` | pass (no dedicated test) |

Milestones 3-5 were tested together in one `make test` run (772 lines)
and committed separately. Every commit is pushed to
`origin/engineering-mission`.

Not run this session: `make test-power`, `make test-virtio`,
`make test-install` (none of the changes touch power, virtio or the
installer; run them before merging).

## Outstanding, in order

From [ROADMAP.md](ROADMAP.md), P1:

1. I/O APIC driver using `acpi_madt()`: route the timer and keyboard
   through it with the PICs masked, PICs kept as fallback (P1.4, F4).
2. APIC timer, calibrated against the PIT (P1.4).
3. File descriptors: `open`, `read`, `write`, `close`, `dup`, `chdir`,
   `getcwd` (P1.2).
4. Interrupt-driven network cards and disk (P1.5, F3).
5. Spinlocks, atomics and per-CPU data on one CPU (P1.6); only then SMP.

Known limits of what was added:

- Ctrl+C on `spawn` ends `spawn`, not its child, which keeps running.
- The shell's `waitpid` can collect any program's status, a child of
  another program's included.
- F7 has no test that measures the memory coming back.

Not started: everything in P2 and P3 (user-space shell and init, SMP,
sockets, mmap, ext2/NVMe, user-space desktop, IPv6, TLS, audio).
