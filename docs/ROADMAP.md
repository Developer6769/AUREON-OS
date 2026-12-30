# Audit and roadmap

An audit of the source (December 2026) and the plan that follows from it.
Every finding names the code it is about, and was confirmed by reading
that code, by a test, or both. Nothing here is planned work described as
done: see [ARCHITECTURE.md](ARCHITECTURE.md) for what exists.

The strategy up to 1.0 is in
[BEYOND_WINDOWS_ROADMAP.md](BEYOND_WINDOWS_ROADMAP.md).

The latest audit (2026-12-30), its ranked weaknesses and the plan made
from them are at the end of [ENGINEERING_AUDIT.md](history/ENGINEERING_AUDIT.md).

## Findings fixed in this audit

Each is its own commit, with a test where the fault can be produced.

| Finding | Where | Fix |
|---|---|---|
| Any host could keep all 8 TCP slots half-open, stopping every outgoing connection | `kernel/net/tcp.c`: `accept_syn()` | Half-open connections expire after 5 s; at most half the slots wait for `tcp_accept()` |
| The kernel could read and write user pages anywhere, not only in its checked copies | `kernel/process/usercopy.c`, `arch/x86_64/exceptions.c` | SMAP, with STAC/CLAC around the copies and AC cleared on every interrupt; fault test `smap` |
| Two threads could be handed the same physical page | `mm/pmm.c`, `mm/vmm.c` | Page allocation and kernel page-table changes run with interrupts off |
| A bad first cluster in a directory entry made an append write a FAT entry into another file's data, or past the volume | `lib/fs/fat.c`: `append_data()`, `get_entry()`, `set_entry()` | Cluster numbers checked; unit test |
| `argc` above 31 was cut in the argument array but not in the count | `kernel/process/process.c`: `build_stack()` | Refused as an error |
| TCP sequence numbers, DNS ids and ports, DHCP ids came from the timer tick | `kernel/net/tcp.c`, `kernel/net/net.c` | `kernel/random.c` (RDRAND, else TSC timing) |
| Any host could fill the ARP cache and push the gateway out; broadcast pings were answered | `kernel/net/net.c`: `handle_arp()`, `handle_icmp()` | RFC 826 cache rule; broadcast echo ignored |
| TCP sent one segment per round trip | `kernel/net/tcp.c`: `tcp_send()` | Go-back-N within the peer's window, 8 segments at most |
| A crash during a FAT write could leave entries pointing at freed or unwritten clusters | `lib/fs/fat.c` | Ordered writes and the volume's clean bit; crash test at every write |
| `read_file` loaded the whole file (up to 8 MiB) into the kernel heap however little was asked for, and could not read a file over 8 MiB at all (F1) | `kernel/process/syscall.c`: `sys_read_file()` | `vfs_read()` reads only what is asked, 16 KiB at a time |
| No stack protector in the kernel (F8) | `Makefile`, `kernel/panic.c` | `-fstack-protector-strong` with a random global canary; fault test `stack-smash` |
| Programs had no working directory of their own: a background program's relative paths moved with the shell's `cd` (F2) | `kernel/process/syscall.c`: `user_path()` | Each program keeps its spawner's directory; boot test `fault dir &` |
| Only the last 32 exit statuses were kept, waited for or not (F5) | `kernel/process/process.c` | A process table: a status is kept until collected; only past 64 programs running or unwaited is the oldest unwaited one given up |
| A finished program's address space and kernel stack were freed only when the next thread was spawned or killed (F7) | `kernel/sched/sched.c`: `reap()` | Also reaped whenever a thread sleeps |
| A kernel thread killed while it held heap memory leaked it: it was marked dead at once (F6) | `kernel/sched/sched.c`: `sched_kill()` | Asked to end; it frees what it holds and returns, or after 1 s is ended by force and its `sched_spawn_owned()` release hook frees what it owns; boot self-test measures the heap |
| The AML interpreter nested terms and blocks without limit (a crafted table ran off the kernel stack), and nested `While` loops and `Sleep` multiplied their limits (F9) | `lib/acpi/aml.c` | 64 levels of nesting in all; one loop and sleep budget per table load or call; unit test with 6000 mutated tables under ASan/UBSan |
| AML `SystemMemory` regions could read and write any physical page, the kernel's own memory included; the RSDT/XSDT and FADT were used unchecked (F9) | `kernel/power/acpi.c`, `mm/pmm.c` | Accesses to RAM the kernel uses refused (`pmm_is_kernel_ram()`); root table signature and checksums, FADT checksum checked |
| The network cards were polled only while something waited on the network, so pings and connections went unanswered otherwise (F3) | `drivers/net/`, `kernel/net/net.c` | A `net` thread handles frames as they arrive: on the e1000e's MSI, other cards every 10 ms; AHCI commands complete by MSI |

## Open findings

| # | Severity | Finding | Where |
|---|---|---|---|
| F4 | Medium | The I/O APIC routes only the ISA IRQs. MSI (the e1000e, AHCI) and MSI-X (virtio-net) work. Every device interrupt goes to CPU 0 | `arch/x86_64/pic.c`, `lapic.c`, `kernel/power/acpi.c` |
| F10 | Info | No access control at all: no users, no file permissions | **Fixed**: accounts, owners, permission bits |

## Roadmap

Priorities: **P0** correctness and security, **P1** architectural
foundations, **P2** major capabilities, **P3** advanced features and
polish. Each item is a milestone of its own, built, tested in QEMU and
documented before the next starts.

### P0: correctness and security

None open. (Audit A13, FPU/SSE state shared between programs: fixed,
`fputest`.)

### P1: foundations

Dependencies are in brackets.

1. **Process structure** apart from the thread: parent, children, (done:
   exit status kept until waited for, working directory), address space,
   later file descriptors. [none]
2. **File descriptors and a stable system call ABI** (done: `open`, `read`,
   `write_fd`, `close`, `seek`, `chdir`, `getcwd`, in `docs/SYSCALL_ABI.md`;
   the path-based calls kept; `stat`, `dup`, `readdir`, `write_at` done).
   Left: descriptors for the console. [1]
3. **Spawn and wait** (done: `spawn(path, argv, envp)`, `spawn_io` with
   standard input and output, `wait`, `kill`, exit statuses). [1]
4. **ACPI MADT, I/O APIC and the APIC timer** (F4; done, with the PICs and
   the PIT kept as fallbacks: `ioapic=off`, `lapictimer=off`). [none]
5. **Interrupt-driven network cards and disk** (F3, done): MSI on the
   e1000e (a 10 ms poll for other cards) and on the AHCI controller, whose
   commands now sleep instead of spinning. [4]
6. **Spinlocks, atomics and per-CPU data** (done), replacing "interrupts
   off" in the allocators and scheduler. Ticket locks
   and atomics (`lib/spinlock.h`, unit-tested with four host threads),
   taken with interrupts off (`arch/x86_64/spinlock.h`, which panics on a
   lock taken twice); the page allocator, the heap, the address spaces and
   each pipe use them (order: heap, then vmm, then pmm), and so do the
   scheduler (its lock held across a context switch), the process table
   and the console (skipped by a panic). Per-CPU data (`smp_cpus[]`, found
   by LAPIC id) and per-CPU lock owners; `lock-twice` fault test. [none]
7. **IOMMU (Intel VT-d)** (done, [PCI.md](hardware/PCI.md#dma-isolation)): a page
   table per device, filled by `dma_alloc()`; blocked accesses reported;
   `make test-iommu`. Not tried on hardware. Left: interrupt remapping,
   AMD-Vi. [none]

8. **Wait queues** (audit A10, done): `kernel/sched/waitq.c`, no lost
   wake-ups (a per-thread wake-up flag); `wait`, thread end, pipes,
   keyboard and serial input (COM1 on IRQ 4), the kernel shell's waits and
   AHCI completion sleep until woken, and so does the desktop's input
   loop. [6]
9. **Block-device layer and driver registry** (audit A4, A5; done,
   [BLOCK_LAYER.md](io/BLOCK_LAYER.md)): a `struct block_device` registered by
   drivers and mounted by the VFS (`ahci0`, `nvme0`), and PCI drivers
   matched from one table. Left: virtio-blk, request queues. [8]

### P2: capabilities

1. **User-space shell and init** (done: `/sbin/init` starts `/bin/sh`;
   pipes, `<` `>` `>>`, background jobs, `wait`, `$?`, variables in the
   environment). The kernel shell stays the one that boots, and the
   fallback, until the user one does everything the boot test types. [P1.1-3]
2. **User-space utilities** (done: `ls`, `cat`, `echo`, `cp`, `mv`, `rm`,
   `mkdir`, `grep`, `wc`, `ps`, `top`, `env` in `/bin`, for `/bin/sh`; the
   kernel shell keeps its own built-ins, which it runs first). [2.1]
3. **SMP:** AP start-up, IPIs, TLB shootdowns, a 4-CPU stress test, and
   threads and programs on every CPU (per-CPU current and idle threads,
   pinning, wake-up IPIs, a LAPIC timer tick per CPU, user-page shootdowns
   when another CPU has the space loaded) are done (`make test-smp`; see
   [SMP_DESIGN.md](smp/SMP_DESIGN.md)), and so are per-CPU run queues with work
   stealing ([SMP_MILESTONE_2.md](smp/SMP_MILESTONE_2.md), `make test-smp8`).
   Left: device interrupts spread over CPUs. [P1.4, P1.6]
4. **Sockets** for programs (TCP done: `connect`, `listen`, `accept`;
   `fetch` and `httpd` are an HTTP client and server in user space),
   and UDP (`udp_open`, `udp_send`, `udp_receive`; the program `udp`),
   `ping` and `nc`. [P1.2]
5. **Memory:** `mmap`/`munmap` for anonymous memory with demand paging
   (done: 16 regions of up to 64 MiB, 32 MiB present per program,
   `memtest`); copy-on-write waits for `fork`. [P1.1]
6. **Storage:** ext2 is done, writes included (`lib/fs/ext2.c`: a disk without
   FAT that holds ext2 mounts at `/disk`; `test_ext2`, `make test-ext2`).
   Left: checking and making ext2 volumes here, a request queue. [P1.5]
7. **Desktop in user space:** begun: the screen and its input by system
   call, and `desk`, a program with terminals in windows, and files, a text
   editor, a calculator, a task manager and settings as programs of their own
   (`user/apps`). A program started from it can have a window of its own, in memory
   the two share (`user/lib/window.h`, `paint`). One started in a terminal covers the
   terminal with its picture. Windows have any size, and tell their program. Copy and paste, menus,
   notifications and a locked screen are there. Left: what the kernel desktop has beyond
   that, and then the kernel desktop out of the kernel. [P1.2, 2.1]

### P3: advanced

IPv6, TLS, USB hubs and storage (keyboards and mice are done,
[USB.md](hardware/USB.md)), audio, groups, real-hardware
testing on a named set of machines.

## How the order was chosen

P0 items are small and close real holes. P1.1-3 come before anything in
user space, because every user-space service needs processes, file
descriptors and spawn/wait, and P1.4-6 come before SMP, because nothing
can run on a second CPU until the shared structures take spinlocks and
interrupts can be routed per CPU. The IOMMU depends on none of these and
none depend on it, so it can be done at any point.
