# Engineering audit

An audit of the source as of `858d28b` (branch
`feature/aureon-kernel-evolution`, 2026-12-20). Every statement below was
checked against the code or a test run, not taken from the other documents.
The earlier audit and its fixes are in [ROADMAP.md](../ROADMAP.md); this one
starts from where that left off.

## Baseline

Run in WSL (Ubuntu 24.04, clang 18) on `858d28b`:

| Command | Result |
|---|---|
| `make check-format` | pass |
| `make unit-test` | 46 suites, 3 112 934 checks, 0 failed |
| clean `make` (kernel + ISO) | builds, 0 compiler warnings |
| `make test-smp` | pass: 4 CPUs, 47 expected lines |
| `make test` | pass: 875 expected lines, screen matches serial |
| `make test-faults` | pass: 22 fault cases |

## Architecture as built

- **Boot:** Limine (UEFI) loads `aureon-kernel.elf` (higher half);
  `kernel/main.c: kmain()` brings up GDT/TSS, IDT, PICs, PMM, VMM, heap,
  framebuffer console, LAPIC/I/O APIC, PIT or LAPIC timer, keyboard,
  scheduler, RNG, AHCI, NIC, network, VFS, ACPI, SMP, in that fixed order.
- **Memory:** bitmap page allocator (`mm/pmm.c`, `mm/page_bitmap.c`) over
  the Limine memory map, non-contiguous regions handled; 4-level paging
  (`mm/page_table.c`, `mm/vmm.c`) with NX, W^X for programs, a guard page
  under every kernel stack and `vmm_alloc_pages()` allocation; a
  boundary-tag heap (`mm/heap.c`) with header checks and double-free
  detection, wrapped by `mm/kheap.c`. Each allocator takes a ticket
  spinlock with interrupts off.
- **Scheduling:** one global run list (`kernel/sched.c`, 64 slots), round
  robin, preemptive on the timer tick, mutexes that block. All threads run
  on the boot CPU.
- **SMP:** application processors start, get per-CPU data, TSS and LAPIC,
  take IPIs and TLB-shootdown requests, and run work handed to them by
  self-tests only (`arch/x86_64/smp.c`). They run no threads.
- **User space:** ring 3 ELF programs (static, position-independent),
  one thread per process, own address space, `syscall` entry with 40-odd
  calls (`docs/SYSCALL_ABI.md`), SMAP/SMEP, file descriptors, pipes,
  `mmap` with demand paging, random stack and mmap bases. `/sbin/init`
  and `/bin/sh` exist; the kernel shell (`kernel/shell.c`, 4.4 k lines)
  is still the one that boots.
- **Files:** a VFS in `kernel/vfs.c` routing paths to a RAM tree
  (`lib/ramfs.c`), `/proc`, `/dev`, and `/disk` (FAT12/16/32 or ext2,
  read-write). No inodes or open-file objects inside the VFS: the
  per-process descriptor table (`kernel/process.c`) keeps a path and an
  offset.
- **Drivers:** PCI scan (`drivers/pci`), AHCI, e1000/e1000e, virtio-net,
  i8042 keyboard and mouse, 16550 UART, PIT, RTC, framebuffer. Each is
  initialised by a fixed call in `kmain()`.
- **Network:** Ethernet, ARP, IPv4, ICMP, UDP, DHCP, DNS, TCP (8
  connections, go-back-N retransmission), HTTP client; sockets for
  programs (TCP only).
- **Desktop:** `kernel/desktop.c` (1.8 k lines) draws windows into the
  framebuffer from ring 0.

## Confirmed implemented and tested

Each has a unit test, a boot-test step or a fault case that would fail
without it: page bitmap, page tables, heap (including double free and
corrupt headers), spinlocks (threaded host test), SMAP (`fault smap`),
stack protector (`stack-smash`), W^X and ELF segment checks (`test_elf`),
FAT (crash at every write, mtools interop), ext2 (fuzzed), AML (fuzzed),
MADT (fuzzed), IPv4/UDP/TCP/ARP/DNS/DHCP parsers (`test_net`, `test_dns`,
`test_dhcp`), TCP half-open expiry, pipes, mmap and demand paging
(`memtest`), ASLR (`memtest aslr`), TLB shootdown across four CPUs
(`make test-smp`, with a mutation check).

## Known bugs and weaknesses

Ordered by impact. Each was confirmed by reading the code named.

| # | Area | Finding | Where |
|---|---|---|---|
| A1 | Security | Randomness is not cryptographic. `random_u64()` is SplitMix64 over a TSC-stirred state, XORed with RDRAND when present. Without RDRAND every value (stack canary, ASLR offsets, TCP initial sequence numbers, DNS ids, ports) follows from the time stamp counter. **Fixed:** ChaCha20 (RFC 8439, `lib/chacha20.c`, test vectors in `test_chacha20`) with fast key erasure, seeded by SHA-256 over RDRAND and TSC samples, reseeded from RDRAND every 1024 calls. Without RDRAND it is still seeded from the TSC only, and the boot log says it is not cryptographic. | `kernel/random.c` |
| A2 | Security / concurrency | `/dev/random` has its own generator: its own RDRAND loop and an xorshift fallback whose `static state` starts at 0, is never seeded and is changed without a lock. **Fixed:** `/dev/random` now reads `random_bytes()`, the locked kernel generator. | `kernel/devfs.c: next_random()` |
| A3 | SMP | Threads run only on the boot CPU; the other CPUs idle. The scheduler has one global `current`, `quantum_left` and `need_switch`, so it cannot run on more than one CPU as written. **Milestone 1 done:** per-CPU current and idle threads, threads and programs on every CPU ([SMP_DESIGN.md](../smp/SMP_DESIGN.md)); per-CPU run queues left. | `kernel/sched.c` **Milestone 2 done:** a run queue per CPU, work stealing ([SMP_MILESTONE_2.md](../smp/SMP_MILESTONE_2.md)). |
| A4 | Drivers | No driver model: every driver is a fixed call in `kmain()`, each scans PCI itself, and nothing records which driver owns which device. | `kernel/main.c`, `drivers/*` **Fixed:** one table of `struct pci_driver`, matched by ids or class, owners recorded ([PCI.md](../hardware/PCI.md)). |
| A5 | Storage | No block-device layer: the VFS calls `ahci_read()`/`ahci_write()` directly, so only one AHCI disk can ever be mounted and no other controller (virtio-blk, NVMe) can be added without editing the VFS. | `kernel/vfs.c` **Step 1 done:** `kernel/block.c`; the VFS reads and writes through the first registered block device, range-checked ([BLOCK_LAYER.md](../io/BLOCK_LAYER.md)). |
| A6 | VFS | No inode or open-file objects: descriptors hold a path and re-resolve it on every access, so a file renamed or removed under an open descriptor is reached by name, not identity; there is no reference counting. | `kernel/process.c`, `kernel/vfs.c` |
| A7 | Security | No users or file permissions (F10); every program may write every file. | **Fixed** (`kernel/users.c`, `kernel/vfs.c`): accounts, owners, permission bits |
| A8 | Security | No IOMMU: e1000, virtio-net and AHCI can DMA anywhere in physical memory. | design **Fixed** where the machine has Intel VT-d: `drivers/pci/iommu.c` ([PCI.md](../hardware/PCI.md#dma-isolation)); legacy virtio in QEMU goes around it. |
| A9 | Attack surface | The shell (4.4 k lines) and the desktop (1.8 k lines) run in ring 0 and parse user input there. | `kernel/shell.c`, `kernel/desktop.c` |
| A10 | Concurrency | `wait` polls every tick (`sched_sleep(1)` in a loop) instead of sleeping until the child exits; there are no condition variables or wait queues. | `kernel/syscall.c: sys_wait()`, `kernel/sched.c` **Fixed (W1):** wait queues (`kernel/waitq.c`); `wait`, thread end, pipes, keyboard and serial input, the shell's waits and AHCI completion sleep until woken. |
| A11 | Interrupts | MSI only; MSI-X (virtio) was not supported, so virtio-net was polled every 10 ms. | `drivers/pci`, `drivers/net/virtio_net.c` **Fixed:** `pci_enable_msix()`, used by virtio-net. |
| A12 | Executables | Programs load at a fixed address (`ET_EXEC` only, no PIE), so their code is not randomized. | `lib/elf.c` **Fixed:** programs are static PIEs, loaded at one of 2^28 random pages (`memtest aslr`). |
| A13 | Security / FPU | The kernel neither saves FPU/SSE state on a switch nor stops programs from using it: it never sets CR4.OSFXSR or CR0.EM/TS itself, so whatever the firmware left decides. Programs are built with `-mno-sse`, but a program that runs SSE or x87 instructions anyway shares those registers with every other program (one could read what another left there). **Fixed:** CR0.EM/TS cleared, MP/NE and CR4.OSFXSR/OSXMMEXCPT set on every CPU; each thread has a 512-byte FXSAVE area, saved and restored at every switch and reset (FCW 0x037F, MXCSR 0x1F80) for a new thread. Programs may use SSE and x87; the kernel still does not (`-mno-sse`, so interrupts need not save it). Test: `fputest` in `make test` (two programs, 2000 switches); dropping FXSAVE/FXRSTOR fails it | `arch/x86_64/`, `kernel/sched.c`, `Makefile` (`-mno-sse`) |

Checked and found sound (no change needed): user-pointer validation
(`kernel/usercopy.c`: range, overflow, `PTE_USER` and write bit per page,
SMAP around every copy); ELF segment bounds, overlap and W^X; PMM
double-free and alignment checks; heap size overflow (`size > SIZE_MAX/2`
refused) and header checks; IPv4/UDP/TCP header length checks against the
buffer; `process_spawn()` claims the process slot under the lock before
the new thread can run; `wait`/`kill` only on one's own children; the APs
never enter the scheduler from an interrupt (`sched_irq_exit()` returns
on CPU != 0).

## Memory management concerns

- Physical memory is a single bitmap with one lock, taken by every CPU;
  a per-CPU page cache would be the next step if it shows up as
  contention (not measured).
- `pmm_alloc_pages(count)` searches for a contiguous run linearly; large
  DMA buffers at run time may fail on a fragmented bitmap. Nothing uses
  large runs after boot today.
- Kernel stacks have guard pages; AP stacks and IST stacks come from
  `vmm_alloc_pages()` and so have them too.
- User-page TLB shootdowns are done: a program's thread can move between
  CPUs, so unmapping its pages or freeing its space shoots down every CPU
  that may hold them (the `[sched] user TLB shootdown` self-test).

## Concurrency concerns

- Lock order is documented (heap → vmm → pmm; process → scheduler) but
  not checked at run time; a lock taken twice on one CPU panics.
- A3 (done): per-CPU `current`, run queues and work stealing; threads run
  on every CPU.
- A10 (fixed): wait queues; their lock is a leaf, and wakers let go of it
  before `sched_wake()`, which takes the thread table's lock.

## Performance bottlenecks

Not measured; listed from the code only. One global scheduler list
searched linearly; `vfs` resolves paths on every descriptor access (A6);
FAT reads a cluster at a time; virtio-net polled (A11).

## Missing abstractions

Driver registry with PCI matching (A4); block device (A5, step 1 done:
`kernel/block.c`); inode, open
file and mount objects (A6); wait queue (A10, done); a
DMA allocation API (needed before an IOMMU, A8); a CSPRNG (A1).

## Recommended order

1. **One cryptographic random generator (A1, A2; done).** Small, contained,
   and every later security feature (canary, ASLR, TCP sequence numbers,
   future TLS) depends on it. ChaCha20 (RFC 8439, with its test vectors),
   seeded from RDRAND and TSC jitter, reseeded from RDRAND; used
   by `/dev/random` too.
2. **Block-device layer and a driver registry (A5, A4).** Removes the
   VFS's hard link to AHCI and the fixed init calls, without changing
   any driver's behaviour; prerequisite for virtio-blk and NVMe.
3. **Per-CPU scheduler state, then threads on the APs (A3; done).** Larger;
   split into: per-CPU `current` and quantum; per-CPU run queues with the
   global lock kept; idle thread per CPU; then letting APs take threads,
   with user-page shootdowns. Tested by `make test-smp` showing threads
   running on every CPU.

Then A10 (wait queues, done), A6 (open-file objects), A11, A8, A7, A9, A12.

## Audit at `425cac5` (five most important improvements)

Verified in the source and by running: every Makefile test target listed
in `make help` passes except `test-install`, `test-power` and `test-fat`
(not run here); `make test-smp16` added and run (16 CPUs online, stress
test passed). Fixed since the first audit: A1, A2 (ChaCha20 generator),
A3 (per-CPU run queues, work stealing, deadlock detection, seeded stress),
A13 (FPU/SSE saved per thread), open-file descriptions (A6, step 1).

| # | Severity | Improvement | Where | Now | Weakness | Proposal | Depends on | Tests |
|---|---|---|---|---|---|---|---|---|
| W1 | High | **Wait queues** (A10) — **done**, see below | `kernel/sched.c` (`sched_wait`, `wait_ended`), `kernel/syscall.c: sys_wait()`, `kernel/pipe.c: pipe_read/pipe_write`, `kernel/shell.c` (keyboard), `kernel/desktop.c`, `kernel/main.c` | Every wait polls: `sched_sleep(1)` in a loop (pipes, `wait`, thread exit); thread 0 halts in place for the keyboard | 10 ms added to every pipe hand-off and `wait`; the table lock taken every tick per waiter (SCHEDULER_BENCHMARKS §5); CPU 0's 50 ms latency maximum; no primitive for block I/O completion, IPC or a user-space console | `struct wait_queue` (lock + waiting thread ids) with `wait_event(q, condition)`; no lost wake-up: a per-thread "woken" flag set by `sched_wake` before the waiter sleeps, checked by `sched_sleep`. Convert thread exit, `wait`, pipes, then the keyboard | none (`sched_sleep`/`sched_wake` exist) | unit test of the queue; SMP race test (wake between check and sleep, seeded); `cat`/`wc` pipeline timing; existing suite |
| W2 | High | **Block-device layer and driver registry** (A5, A4) | `kernel/vfs.c: disk_read()/disk_write()` call `ahci_read/ahci_write`; `kernel/main.c` calls each driver; each scans PCI | One AHCI disk, fixed | No virtio-blk, NVMe or second disk without editing the VFS; nothing records which driver owns a device | `struct block_device` (sector size, count, read/write ops, name) registered by drivers; VFS mounts by device; `struct pci_driver` match table walked once | W1 for request completion | unit test with a RAM block device; FAT and ext2 on it; existing AHCI boots |
| W3 | High | **DMA isolation** (A8) — **done** for Intel VT-d | `drivers/net/e1000.c`, `virtio_net.c`, `drivers/storage/ahci.c` | Devices get physical addresses of kernel pages directly | A faulty or hostile device (or a driver bug) can DMA over any memory | `dma_alloc_pages(device, ...)` API first, then VT-d page tables per device in QEMU (`-device intel-iommu`) | W2 (a device object to hang the domain on) | DMA to an unmapped address faults and is reported; drivers unchanged in behaviour |
| W4 | High | **Ring-0 user interface and no access control** (A9, A7/F10) | `kernel/shell.c` (4.4 k lines), `kernel/desktop.c`, `kernel/editor.c`; no uid in `kernel/process.h` | The shell, desktop and editor parse input in ring 0; every program may write every file | A parsing bug in 6 k lines of UI code is a kernel compromise; no isolation between programs' files | User-space console via a descriptor, `/bin/sh` as the default shell with the kernel shell kept for recovery; then a uid per process and owner/mode per file | W1 (blocking console reads), console descriptors (ROADMAP P1.2) | existing `sh` sessions through the new console; permission tests in `fault` |
| W5 | Medium | **Interrupt distribution and fixed thread table** (F4, `SCHED_MAX_THREADS`) | `arch/x86_64/irq.c`, `ioapic.c`, `drivers/pci` MSI setup; `kernel/sched.h` | Every device interrupt goes to CPU 0; 16 thread slots for the whole system | CPU 0 is also the busiest (thread 0, see SCHEDULER_BENCHMARKS); on 16 CPUs at most ~12 programs can run at once and `spawn` fails beyond | MSI destination per device, spread over CPUs (patch prepared); threads allocated from the heap, the table kept as an index | none | `/proc/cpuinfo` interrupts per CPU; spawn until refused, then all freed (resource exhaustion) |

Smaller findings from the same pass:

- **Random numbers:** without RDRAND the generator is seeded from TSC
  timing only. The boot log says so ("not cryptographic"), but nothing
  else does: `/dev/random`, the stack canary and ASLR take TSC-only
  output silently. Consumers that need cryptographic strength (none yet;
  TLS later) must be able to check. (`random_hardware()`, which had no
  callers, was removed in the cleanup pass after 40a298a; bring back such
  a query with its first consumer.)
- **TCP:** header parsing is unit-tested (`tests/unit/test_net.c`), but
  the state machine in `kernel/tcp.c` had no fuzz test. **Fixed:**
  `tests/unit/test_tcp.c` runs it against a hostile peer. Sending data on
  SYNs too, it found that such data was taken into an open connection, one byte off.
- **ext2** is read-only; FAT is the only writable disk filesystem.
  **Fixed:** `lib/ext2.c` writes too, checked by `e2fsck` in
  `tests/unit/test_ext2.c` and `make test-ext2`.

**Selected next task: W1, wait queues.** It has no dependencies, it is
small (the primitives `sched_sleep` and `sched_wake` exist), and W2 (I/O
completion), W4 (a blocking console) and the pipe, `wait` and keyboard
latencies all depend on it. W3 is a larger security gain but needs W2's
device objects first.

### W1 done: wait queues

`kernel/waitq.c`: a waiter lists itself (`wait_prepare`), checks its
condition, then sleeps (`wait_sleep`) unless woken since it listed
itself; `wait_finish` takes it off. A wake-up cannot be lost between the
check and the sleep: `sched_wake()` on a thread not yet asleep sets its
`wake_pending` flag, which makes the sleep return at once, and a kill
request sets it too. `wait_wake_all` and `wait_wake_one` (oldest first,
skipping threads that ended). Waiting ids are kept by `lib/wait_list.h`
(unit-tested against a model); a list full of ids of threads killed while
listed wakes everyone and starts over. The queue's lock is a leaf.

Converted: thread end (`sched_exit()` marks itself dead, lets go of its run
queue's lock with interrupts still off, and wakes the queue before
switching away; a forced end in `reap()` is announced by `free_reaped()`),
`sys_wait`, `sched_wait`, pipe reads, writes and closes, `sys_read_key`,
the kernel shell's key wait (it sleeps now, instead of halting while
counted as running on CPU 0), its foreground wait, `waitpid`, `kill` and
`top`, and AHCI command completion. COM1's receive interrupt (IRQ 4) is
enabled so serial input wakes waiters instead of being polled.

Tested by seeded races at boot (`waitq_self_test`, `pipe_race_test`; see
TESTING.md) and measured (SCHEDULER_BENCHMARKS.md §6): a pipe round trip
went from 10 ms to 0.05-0.35 ms, starting a program and waiting for it
from 10 ms to 0.2-2 ms.

The desktop's input loop sleeps on the same queue since. Left: the kernel
shell wakes once a second for its clock (and a tick after a serial byte,
to tell Esc from an escape sequence); every thread end wakes every waiter
for any thread end (few waiters, so not measured as a cost); mutexes keep
their own blocking; the network thread and virtio-net still poll (A11).

## Cleanup pass after `40a298a` (no new features)

Static analysis (`clang --analyze` over every kernel and user source, and
`-Wcomma -Wshorten-64-to-32 -Wconditional-uninitialized` and others):
the remaining reports are false positives or intended (the self-tests'
double free), except the two fixed below. Unreferenced global functions
were found from the object files' symbols.

Fixed:

- **Lost kill before a sleep:** a request to end that came while a
  thread was awake was left in `wake_pending`, which plain `sched_sleep()`
  ignored; a program killed just before `SYS_SLEEP` could not be ended
  (user programs end only on their way back to user mode). Boot
  self-test added; a huge sleep no longer wraps around.
- **AHCI port lock:** a spin-and-yield flag that a killed thread could
  leave set for ever; now a kernel mutex (waiters sleep, and a holder is
  never ended mid-command).
- **Lost wake-ups:** the network receiver could miss a frame's interrupt
  during `net_poll()` (it then waited up to 1 s); the desktop halted in
  place every tick instead of sleeping on `input_wait`.
- **RAM files:** each append copied the whole file (O(n²) for a file
  written in pieces); the room now doubles.
- `log_mount()` printed uninitialized values if the disk went away;
  `worm` divided by zero on a tiny screen.
- Dead code removed: `random_hardware()`, `process_resident_pages()`,
  `vmm_kernel_root()`, `framebuffer_put_pixel()`, `ahci_read()` and
  `ahci_write()` (the block layer is the only way to the disk).
- Comments that still described a single-CPU kernel (heap, PMM, VMM).
- `test-smp8` could wait 15 minutes for a job id that a busy program's
  output had prefixed; the boot test's job ids come from one constant.

Left as they are (each a feature or a redesign): `vfs_write_at()` rewrites
the whole file (needs a write at an offset in FAT and ramfs); the
network stack's short waits halt until the next interrupt rather than
sleeping on a queue (they already give the CPU to ready threads); the
items A6, A7, A8, A11 and A12 above.

## Second cleanup pass (no new features)

- **Copies:** `memcpy`, `memset` and `memmove`'s forward copy use
  `rep movsb` / `rep stosb` in place of byte loops (`test_string`); the
  AHCI bounce buffer and the NIC drivers' frame copies use them too.
- **FAT reads:** whole sectors go from the disk straight into the
  caller's buffer, one request per run of neighbouring clusters (at most
  256 sectors), not one per sector through the cache; changed cached
  sectors in the run are written first (`test_fat`: request count,
  scattered files, a sector changed in the cache).
- **e1000 padding:** a short frame's padding was zeroed twice (a
  `memset` was added beside the loop that already did it, on a wrong
  reading of a stale comment); one is left. There was no leak: a packet
  capture of `make test` showed every padded frame ending in zeros.
- `SYS_SLEEP` rounded milliseconds up with `ms + tick - 1`, which wrapped
  for a huge time to a sleep of almost nothing.
- Stale audit notes (single-CPU memory and TLB remarks) brought up to
  date.
- Pages are zeroed with `memset` (each demand-paged user page, kernel
  allocations, a new thread's FPU area, `kzalloc`), and the RAM
  filesystem, FAT and packet code copy through `memcpy`, not their own
  byte loops.
- **Desktop:** each frame wrote every pixel to the framebuffer (a few
  times a second for the clock alone). A third buffer now keeps what the
  screen shows, and a frame writes only each row's changed span; coming
  back from a program on the console draws the whole screen (`make
  test`: the status bar after Calendar; without that, it reads blank).
- **Writes at an offset to files in memory** (`write_at`): the whole file
  was read and written again, O(file size) per write, in two turns of
  the file system's lock, so a write by another CPU between them was
  lost. A file in memory is now written in place in one turn
  (`ramfs_write_at()`, room doubled as for appends; `test_ramfs`). On
  the disk the file is still read and written again, but in one turn, so no
  write is lost (FAT has no write at an offset).
- **Network waits:** a thread waiting for a reply (ARP, ping, DNS, UDP,
  TCP) halted its CPU with `sti; hlt` when no other thread was ready at
  that moment, so a thread made ready just after waited for an
  interrupt there. It now sleeps on a queue the card's interrupt wakes,
  for at most one tick; `sched_others_ready()` had no other caller and
  is gone. Covered by every network step of `make test` and
  `test-virtio` (virtio-net has no interrupt: the tick wakes it).

## Audit at `9bb1dfa` (2026-12-26)

The kernel, memory, file system, driver and network code read again for
defects, with the clang static analyzer over the kernel's C code (8 warnings:
2 are deliberate fault tests, the other 6 looked like false positives on a
reading) and 4100 damaged FAT volumes under ASan and UBSan. Not read in full:
the desktop, the console, most of the kernel shell, the second half of the
AML interpreter and `kmain()`.

### Fixed

| Severity | Defect | Commit |
|---|---|---|
| High | `checkfs -f` freed clusters still in use when it could not read a directory | `f5d48f5` |
| High | An append to a FAT file whose chain is longer than its size went to the wrong cluster; a looped directory was read for ever | `f5d48f5` |
| High | Any user's program linked into the last page of user space could make the kernel return to an address that is none, a fault in ring 0 (from the processor manuals; QEMU without KVM does not show it) | `9b4fb3b` |
| High | A program's image was not counted: one file with a large `p_memsz` could take all memory | `9b4fb3b` |
| High | `httpd` run by root sent any file to anyone, the password hashes included | `6822ee3` |
| Medium | A kernel panic when memory ran out at a page table | `2ab5b44` |
| Medium | A killed thread could be ended just after it took a mutex, which then stayed locked | `02de2aa` |
| Medium | An NMI, double fault or machine check in ring 3 was taken for the program's fault, and the kernel went on | `11a302b` |
| Low | The gap a write past a file's end fills was not counted before it was made: a user's files in memory could pass their 16 MiB by up to 1 MiB (the commit's text says 16 MiB a time; a file holds 1 MiB at most) | `73c253b` |
| Low | A long write to the console or a socket went on after its program was killed | `b55ec4b` |
| Low | A connection's first sequence number was set only after the wait for ARP | `c280aa6` |
| Low | A peer offering an MSS of 1 got a frame for every byte | `d5a135f` |

Without a test of their own, because the moment cannot be forced from
outside: `2ab5b44` (the exact branch), `02de2aa`, `b55ec4b`, `c280aa6` and
the MSS limit.

### Changes a user can notice

- A program's image, stack and `mmap` memory together are limited to
  32 MiB, and those of a user to 64 MiB; before, only `mmap` counted.
- Root's `httpd` no longer serves what only root or one user may read. A
  user can serve their own home.
- `restrict` knows a fourth right, bit value 8 (`DENY_ROOT`); see
  [SYSCALL_ABI.md](../SYSCALL_ABI.md).

### Found, not fixed

- A RAM file's room doubles as it grows, and is counted only from the next
  write on: a user's files can pass their 16 MiB by less than 1 MiB.
- With more than 256 holes in the kernel's address space, the addresses (not
  the memory) of further ones are lost, out of 64 GiB.

### Fixed afterwards

- **High:** creating and removing files could panic the kernel. With 256
  holes in its address space there was no room to list one more, which was
  taken for a corrupt range. The audit first called this a minor limit; the
  new `memtest holes` (700 files, every other one removed) panicked at once.
- A write at an offset to a FAT file wrote the whole file again, and a power
  loss in between could leave it empty. `fat_write_at()` writes in place; cut
  short, only the bytes being written may be old or new. On a full disk what
  the file held stays (`test_fat`: 900 random writes against a model, a power
  loss at every write; `fault on-disk`).
- A program's fault report is one console write, so those of several CPUs no
  longer mix.
- **High:** opening a file in the desktop put its name in a command line. Any
  user could make a file in `/tmp` named `x" | command "`, and whoever opened
  it there, root included, ran the command. The path now goes straight to
  the editor (`fault quote` and a desktop step of `make test`; the old code
  ran the command).
- **Medium:** the desktop cut file names to 63 characters, so Delete or Enter
  could act on another file, the one with the shorter name. Names are kept
  whole, and a path that is too long is refused.
- **Low:** a firmware table with `DerefOf (RefOf (Zero))` made the AML
  interpreter read address 0, a panic at boot (`test_aml`).
- A user's home may take at most half of the disk (`fat_tree_clusters()`,
  `disk_may_grow()`; `memtest disk`). Before, one user could fill it. Someone
  who has more than that already keeps it, but can add nothing.
- Merged from a branch: `desk`, a window system in ring 3, ext2 writes, `ping`
  and `nc` as programs. Fixed on the way in: both sides had given `restrict`'s
  bit 8 a meaning (`DENY_ROOT` keeps it, `DENY_SCREEN` is 16); `chmod` passed
  over `DENY_ROOT`; ext2 had no quota (`memtest fill`, `make test-ext2`).
- **Low:** `ls` and `desk` had room for names of 127 bytes, ext2 allows 255:
  one longer name ended the list, and hid what came after it.

The AML interpreter, the console and the desktop's file, text and window
handling are now read as well; most of the kernel shell and the desktop's
drawing are not.

## Audit at `14eb5c2` (2026-12-30)

Read for it: memory management, scheduler, SMP start, system calls and user
copies, pipes, accounts, the VFS and RAM file system, the network stack, the
ELF loader and the storage, network, USB and PCI drivers; most of FAT and
ext2. Not read this time: the AML interpreter, the I/O APIC and IOMMU code,
the PS/2 drivers, the kernel shell and both desktops.

### Fixed

- **High:** an open file was only a path. Writing through a descriptor whose
  file had been removed made the file again, or changed whichever file had the
  name by then; `open` checked, emptied and opened in three steps, so
  `OPEN_APPEND` could empty a file made in between. An open file now stays the
  one that was opened (`struct vfs_file`; `filetest`, `filetest disk`,
  `test_ramfs`).
- **Low:** any program could read the kernel's table addresses with SIDT and
  SGDT. UMIP is on where the processor has it (`fault tables`).
- **Low:** TCP answered segments sent to the broadcast address, or from an
  address that is no host's: one forged SYN could take a slot, and its answer
  went to everyone (`test_tcp`). UDP to port 0 filled the queue of a free slot
  (`test_net`).
- **Low:** a background program could clear the screen and move the cursor over
  what the program in front had written (`fault dir &`).
- **Low:** freed heap memory kept its contents, so a use after free went
  unnoticed. It is overwritten with an invalid address (`test_heap`).

### The most important weaknesses left

| # | Severity | Weakness | Security impact | Work |
|---|---|---|---|---|
| 1 | High | The kernel shell, both consoles and one desktop run in ring 0, on names, files and network data others choose | A bug there is a kernel bug | Large |
| 2 | Medium | No common inode, mount table or operation table: every VFS function has an `if` per file system, and a removed file on the disk cannot be read on | Each new file system adds unchecked paths | Medium |
| 3 | Medium | No page-table isolation: the kernel stays mapped in every program | Kernel memory can leak on processors open to Meltdown | Medium |
| 4 | Medium | The kernel is always loaded at one address | A known address for any other bug | Medium |
| 5 | Medium | TCP has 8 connections, 4 waiting ones, no SYN cookies and no TIME_WAIT | A host on the network can keep a server's slots busy | Medium |
| 6 | Medium | One mutex for all files, one for the network; one disk command at a time through one bounce page | None; the limit on speed with several CPUs | Medium |
| 7 | Medium | Tests run in QEMU only | Unknown behaviour on hardware | Large |
| 8 | Low | An uncollected exit status is given up for any user's new program when the table of 64 is full | One user can lose another's status | Small |
| 9 | Low | Every device interrupt goes to CPU 0; unmapping sends one IPI per page | None | Medium |

### Plan

1. VFS steps 2 and 3 ([VFS_DESIGN.md](../io/VFS_DESIGN.md)): operation tables, then
   the mount table. No change seen from outside, so every test stays.
2. Small: exit statuses given up per user (8).
3. TCP: TIME_WAIT and SYN cookies (5).
4. A request queue under the block layer, then virtio-blk on it (6).
5. What the kernel desktop has beyond `desk` as programs, then the kernel
   desktop out of ring 0 (1). Page-table isolation and a random load address
   (3, 4) can be done at any point.

### Fixed afterwards

- Weakness 2, in part (step 1 of the plan): the VFS has a mount table and one
  operation table per file system, so each function checks permissions in one
  place and has no `if` per file system. Left: common inodes, and reading on in
  a file removed from the disk.
