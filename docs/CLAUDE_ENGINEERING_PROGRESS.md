# Engineering progress

A running log of the engineering mission: what was done, how it was
tested, and what comes next. The audit and the plan are in
[ROADMAP.md](ROADMAP.md); what exists is in [ARCHITECTURE.md](ARCHITECTURE.md).

Branch: `main` (merged from `engineering-mission`, which is kept)
(https://github.com/Developer6769/AUREON-OS).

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
| 6 | IDT gate for the LAPIC spurious vector; LAPIC id/EOI/LINT0 helpers; I/O APIC driver; ISA IRQs moved to the I/O APIC, PICs as fallback (`ioapic=off`) | `e062195`, `bba550f`, `9e55267`, `ce34963`, `9456520`, `79b7aca` | build each; `make test`, `make test-faults` on the switch | pass, 773 lines, 21 fault cases |
| 7 | i8042 read once at the I/O APIC switch; LAPIC timer calibrated against the PIT and reported | `b2f335f`, `be9eb1d`, `4c8103f`, `a826cff` | `make test` | pass, 774 lines; 62.9 MHz under QEMU |
| 8 | Open files: a table per program; `open`, `close`, `read`, `write_fd`, `seek`, `chdir`, `getcwd`; `copy` program; `fault files` | `bb489a2` to `e4518e7` | build each; `make test` | pass, 795 lines |
| 9 | `stat` system call, wrapper, checks in `fault files` | `1f5327c` to `4cc3084` | build each; `make test` | pass, 797 lines |
| 10 | LAPIC timer as the tick: vector 0x30 (IRQ 16), periodic at the PIT tick's period, PIT IRQ masked; `lapictimer=off` keeps the PIT | `d7dae5c` to `7b48eb7` | build each; `make test`, `make test-faults`, `make test-power`, `make test-install`, `make test-virtio` | pass, 798 lines, 21 fault cases, shutdown, reboot, install, installed, virtio |
| 11 | Audit of the docs against the code: boot log said 16 IRQ gates (17 since vector 0x30), now tied to `IDT_IRQ_COUNT` by a static assert; stale "Planned" rows in MEMORY, PCI, TIMER, VIRTUAL_MEMORY, ARCHITECTURE, INTERRUPTS; TESTING.md missing three CI targets; README's syscall list (15 of 25) and command count (80 of 81) | `0dde6a4` to `348fa22` | build, check-format, `fault-de` boot; `make test` after | see below |
| 12 | `make test-fallback` (in CI): boots with `ioapic=off lapictimer=off`, types `sleep 1` and `uptime`, powers off | see git log | `make test-fallback`; mutation (PIT masked with the LAPIC timer off) fails it on `aureon> uptime` | pass, 46 lines |

Milestones 3-5 were tested together in one `make test` run (772 lines)
and committed separately. Every commit is pushed; since milestone 6, straight to `origin/main`.

`make test-power`, `make test-install` and `make test-virtio` were run
after milestone 10 and passed. The `ioapic=off` and `lapictimer=off`
fallbacks are tested since milestone 12.

On `d1ea719` every target was run and passed: check-format, unit-test
(42 suites), `make test` (798 lines), `make test-faults` (21 cases),
`make test-power`, `make test-install`, `make test-virtio`,
`make test-fallback`.

## Outstanding, in order

From [ROADMAP.md](ROADMAP.md), P1:

1. `dup`, `readdir`, writing at an offset (rest of P1.2).
2. Interrupt-driven network cards and disk (P1.5, F3).
3. Spinlocks, atomics and per-CPU data on one CPU (P1.6); only then SMP.

Known limits of what was added:

- Ctrl+C on `spawn` ends `spawn`, not its child, which keeps running.
- The shell's `waitpid` can collect any program's status, a child of
  another program's included.
- F7 has no test that measures the memory coming back.

Not started: everything in P2 and P3 (user-space shell and init, SMP,
sockets, mmap, ext2/NVMe, user-space desktop, IPv6, TLS, audio).
