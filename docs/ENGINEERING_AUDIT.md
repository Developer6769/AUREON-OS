# Engineering audit

An audit of the source as of `858d28b` (branch
`feature/aureon-kernel-evolution`, 2026-12-20). Every statement below was
checked against the code or a test run, not taken from the other documents.
The earlier audit and its fixes are in [ROADMAP.md](ROADMAP.md); this one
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
- **User space:** ring 3 ELF programs (static, fixed address, `ET_EXEC`),
  one thread per process, own address space, `syscall` entry with 40-odd
  calls (`docs/SYSCALL_ABI.md`), SMAP/SMEP, file descriptors, pipes,
  `mmap` with demand paging, random stack and mmap bases. `/sbin/init`
  and `/bin/sh` exist; the kernel shell (`kernel/shell.c`, 4.4 k lines)
  is still the one that boots.
- **Files:** a VFS in `kernel/vfs.c` routing paths to a RAM tree
  (`lib/ramfs.c`), `/proc`, `/dev`, and `/disk` (FAT12/16/32 read-write,
  ext2 read-only). No inodes or open-file objects inside the VFS: the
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
| A3 | SMP | Threads run only on the boot CPU; the other CPUs idle. The scheduler has one global `current`, `quantum_left` and `need_switch`, so it cannot run on more than one CPU as written. **Milestone 1 done:** per-CPU current and idle threads, threads and programs on every CPU ([SMP_DESIGN.md](SMP_DESIGN.md)); per-CPU run queues left. | `kernel/sched.c` **Milestone 2 done:** a run queue per CPU, work stealing ([SMP_MILESTONE_2.md](SMP_MILESTONE_2.md)). |
| A4 | Drivers | No driver model: every driver is a fixed call in `kmain()`, each scans PCI itself, and nothing records which driver owns which device. | `kernel/main.c`, `drivers/*` |
| A5 | Storage | No block-device layer: the VFS calls `ahci_read()`/`ahci_write()` directly, so only one AHCI disk can ever be mounted and no other controller (virtio-blk, NVMe) can be added without editing the VFS. | `kernel/vfs.c` |
| A6 | VFS | No inode or open-file objects: descriptors hold a path and re-resolve it on every access, so a file renamed or removed under an open descriptor is reached by name, not identity; there is no reference counting. | `kernel/process.c`, `kernel/vfs.c` |
| A7 | Security | No users or file permissions (F10); every program may write every file. | design |
| A8 | Security | No IOMMU: e1000, virtio-net and AHCI can DMA anywhere in physical memory. | design |
| A9 | Attack surface | The shell (4.4 k lines) and the desktop (1.8 k lines) run in ring 0 and parse user input there. | `kernel/shell.c`, `kernel/desktop.c` |
| A10 | Concurrency | `wait` polls every tick (`sched_sleep(1)` in a loop) instead of sleeping until the child exits; there are no condition variables or wait queues. | `kernel/syscall.c: sys_wait()`, `kernel/sched.c` |
| A11 | Interrupts | MSI only; MSI-X (virtio) is not supported, so virtio-net is polled every 10 ms. | `drivers/pci`, `drivers/net/virtio_net.c` |
| A12 | Executables | Programs load at a fixed address (`ET_EXEC` only, no PIE), so their code is not randomized. | `lib/elf.c` |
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

- Physical memory is a single bitmap with one lock: fine for four CPUs;
  a per-CPU page cache would be the next step once threads run on APs.
- `pmm_alloc_pages(count)` searches for a contiguous run linearly; large
  DMA buffers at run time may fail on a fragmented bitmap. Nothing uses
  large runs after boot today.
- Kernel stacks have guard pages; AP stacks and IST stacks come from
  `vmm_alloc_pages()` and so have them too.
- User-page TLB shootdowns are not needed yet (one thread per process,
  threads on one CPU); they become needed with A3.

## Concurrency concerns

- Lock order is documented (heap → vmm → pmm; process → scheduler) but
  not checked at run time; a lock taken twice on one CPU panics.
- A3 is the main one: per-CPU `current` and run queues are needed before
  any thread runs on an AP.
- A10: no sleeping primitive besides mutexes and `sched_sleep()`.

## Performance bottlenecks

Not measured; listed from the code only. One global scheduler list
searched linearly; `vfs` resolves paths on every descriptor access (A6);
FAT reads a cluster at a time; virtio-net polled (A11).

## Missing abstractions

Driver registry with PCI matching (A4); block device (A5); inode, open
file and mount objects (A6); wait queue / condition variable (A10); a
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
3. **Per-CPU scheduler state, then threads on the APs (A3).** Larger;
   split into: per-CPU `current` and quantum; per-CPU run queues with the
   global lock kept; idle thread per CPU; then letting APs take threads,
   with user-page shootdowns. Tested by `make test-smp` showing threads
   running on every CPU.

Then A10 (wait queues), A6 (open-file objects), A11, A8, A7, A9, A12.
