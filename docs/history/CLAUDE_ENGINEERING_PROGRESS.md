# Engineering progress

A running log of the engineering mission: what was done, how it was
tested, and what comes next. The audit and the plan are in
[ROADMAP.md](../ROADMAP.md); what exists is in [ARCHITECTURE.md](../ARCHITECTURE.md).

Branch: `main` (merged from `engineering-mission`, which is kept)
(https://github.com/Developer6769/AUREON-OS).

## How to test

Builds and tests run in WSL (Ubuntu 24.04, clang 18):

```
make check-format && make unit-test && make      # ~20 s
make test-faults                                 # 22 cases, ~5 min
make test-smp                                    # four CPUs, ~2 min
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

## Outstanding

The items once listed here (`dup`, `readdir`, `write_at`; interrupt-driven
cards and disk; spinlocks and per-CPU data) are done: see the checklist
below. What is open is in [ENGINEERING_AUDIT.md](ENGINEERING_AUDIT.md) and
[ROADMAP.md](../ROADMAP.md).

Known limits of what was added:

- Ctrl+C on `spawn` ends `spawn`, not its child, which keeps running.
- The shell's `waitpid` can collect any program's status, a child of
  another program's included.
- F7 has no test that measures the memory coming back.

Not started: block layer and NVMe, the desktop in user space, IPv6, TLS,
audio, users and permissions.

## Mission checklist (second mission, from 2026-12-19)

Kept up to date after every milestone so the work can resume from here.
Commits are local only: this mission does not push without the owner's
say-so. `[x]` done and tested, `[~]` in progress, `[ ]` not started.

Known issues (ROADMAP.md, open findings):

- [x] F6: killed kernel threads leak heap memory. `sched_kill()` now asks
  the thread to end; it ends by itself (freeing what it holds) once it
  sees `sched_exit_requested()`, or is ended by force after
  `SCHED_KILL_GRACE_TICKS` and its `sched_spawn_owned()` release hook frees
  what it owns. Boot self-test `kill_frees_test()` checks both paths, the
  hook running exactly once, and the heap's allocation count coming back.
- [x] F9: AML nesting limit (64), one loop/sleep budget per call, AML
  `SystemMemory` kept out of kernel RAM (`pmm_is_kernel_ram()`), RSDT/XSDT
  signature and checksum, FADT checksum. `test_aml`: 6000 mutated or cut
  tables under ASan/UBSan, deep nesting, endless nested loops. Mutation:
  without the limit ASan reports a stack overflow.
- [ ] F3: interrupt-driven network cards (P1.5).
- [ ] F4: MSI.
- [ ] F10: users and file permissions (P3).

- [x] P1.2: `dup`, `readdir`, `write_at` (`832e892`); `fault files`
  checks each. Boot test 811 lines.
- [x] P1.3: `spawn(path, argv, envp)`, environment on the program's stack,
  `getenv`/`environ`, kernel shell variables exported; `env` program.
- [x] Pipes (`kernel/pipe.c`, `lib/byte_queue.c` with unit test, boot
  self-test), per-program standard input/output, `spawn_io`, `pipe`,
  `kill`, `read_in`, `remove`, `mkdir`; everything a program has open
  closed at its exit.
- [x] P2.1/P2.2: `/bin/sh` (pipes, redirection, `&`, `;`, quotes,
  variables, `$?`, builtins) and `/sbin/init`; `echo cat ls cp mv rm mkdir
  grep wc ps top` in `/bin`. Boot test steps for each.
- [x] P1.6: ticket spinlocks and atomics (`lib/spinlock.h`, threaded unit
  test with a mutation check); pmm, heap, vmm, pipes, scheduler (lock held
  across context_switch), process table and console converted; per-CPU
  data and per-CPU lock owners; waits poll for shootdowns; `lock-twice`
  fault case.
- [x] P2.3 SMP milestone 1 (`1e0025c`, [SMP_DESIGN.md](../smp/SMP_DESIGN.md)):
  threads and programs on every CPU. Earlier: APs started
  via Limine MP (before bootloader memory is reclaimed), own stacks/TSS/
  LAPIC, idle with interrupts on; IPIs on 0x33; TLB shootdown of kernel
  pages; stop on panic. `make test-smp` (4 CPUs: stress, shootdown; a
  mutation without the shootdown fails it).
- [x] SMP milestone 2 ([SMP_MILESTONE_2.md](../smp/SMP_MILESTONE_2.md)): no global
  lock per tick; a run queue per CPU with work stealing; `/proc/sched`;
  `make test-smp8`.
- [x] F3 / P1.5 (network): `net` receiver thread; MSI (`pci_enable_msi`,
  vector 0x31) on the e1000e, 10 ms polling otherwise; `sched_wake`;
  `netstat` counts interrupts. AHCI: MSI on vector 0x32, a command's
  thread sleeps until it (polled when interrupts are off); `disk` counts
  them. Left: MSI-X (virtio).
- [x] P2.5 memory: `mmap`/`munmap` (calls 34, 35) with demand paging in
  the page-fault handler and `user_range()`; 32 MiB resident cap; `memtest`
  stress program (mutation check: a munmap that frees nothing is caught).
- [x] ASLR (partial): random stack top (16 bits of pages) and mmap base
  (24 bits); `memtest aslr` compares two runs. Code stays fixed (no PIE).
- [x] P2.4 TCP sockets for programs: `connect` (with DNS), `listen`,
  `accept` (calls 36-38), errors -10/-11; read/write/close on them;
  sockets closed at exit with interrupts on. `fetch` HTTP client; boot
  test fetches a page, a 404, 200000 bytes through a pipe, a refusal.
- [x] P1.5 (part) ext2, read-only: `lib/ext2.c`; `/disk` mounts it when
  the disk holds no FAT (writes: read-only; checkfs: not FAT). test_ext2:
  mke2fs images at 1 and 4 KiB blocks, indirect blocks, a hole, 4000
  fuzzed images; a removed bounds check is caught. Tried in QEMU on a
  mke2fs disk. Left: ext2 writes, block queue, NVMe.
- [ ] P1.7 IOMMU.
- [ ] P2: copy-on-write, block layer, ext2 writes,
  NVMe, desktop in user space. P3: IPv6, TLS, USB, audio, users and
  permissions (F10).
