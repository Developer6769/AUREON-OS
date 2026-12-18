# Audit and roadmap

An audit of the source (December 2026) and the plan that follows from it.
Every finding names the code it is about, and was confirmed by reading
that code, by a test, or both. Nothing here is planned work described as
done: see [ARCHITECTURE.md](ARCHITECTURE.md) for what exists.

## Findings fixed in this audit

Each is its own commit, with a test where the fault can be produced.

| Finding | Where | Fix |
|---|---|---|
| Any host could keep all 8 TCP slots half-open, stopping every outgoing connection | `kernel/tcp.c`: `accept_syn()` | Half-open connections expire after 5 s; at most half the slots wait for `tcp_accept()` |
| The kernel could read and write user pages anywhere, not only in its checked copies | `kernel/usercopy.c`, `arch/x86_64/exceptions.c` | SMAP, with STAC/CLAC around the copies and AC cleared on every interrupt; fault test `smap` |
| Two threads could be handed the same physical page | `mm/pmm.c`, `mm/vmm.c` | Page allocation and kernel page-table changes run with interrupts off |
| A bad first cluster in a directory entry made an append write a FAT entry into another file's data, or past the volume | `lib/fat.c`: `append_data()`, `get_entry()`, `set_entry()` | Cluster numbers checked; unit test |
| `argc` above 31 was cut in the argument array but not in the count | `kernel/process.c`: `build_stack()` | Refused as an error |
| TCP sequence numbers, DNS ids and ports, DHCP ids came from the timer tick | `kernel/tcp.c`, `kernel/net.c` | `kernel/random.c` (RDRAND, else TSC timing) |
| Any host could fill the ARP cache and push the gateway out; broadcast pings were answered | `kernel/net.c`: `handle_arp()`, `handle_icmp()` | RFC 826 cache rule; broadcast echo ignored |
| TCP sent one segment per round trip | `kernel/tcp.c`: `tcp_send()` | Go-back-N within the peer's window, 8 segments at most |
| A crash during a FAT write could leave entries pointing at freed or unwritten clusters | `lib/fat.c` | Ordered writes and the volume's clean bit; crash test at every write |

## Open findings

| # | Severity | Finding | Where |
|---|---|---|---|
| F1 | Medium | `read_file` loads the whole file into the kernel heap, whatever the program's buffer: asking for 16 bytes of a file makes the kernel allocate the whole file (up to `VFS_READ_MAX`, 8 MiB), and a file over 8 MiB cannot be read at all | `kernel/syscall.c`: `sys_read_file()` calls `vfs_read_all()` |
| F2 | Medium | Programs have no working directory of their own: relative paths are resolved against the shell's, so a background program's paths change when the shell changes directory | `kernel/syscall.c`: `user_path()` uses `shell_cwd()` |
| F3 | Medium | The network cards are polled: while nothing in the kernel waits on the network (and the desktop's Network window is closed), pings and connections go unanswered and frames pile up in the card's ring | `drivers/net/`, `kernel/net.c` |
| F4 | Medium | Interrupts only through the legacy PICs; the MADT is not read, so there is no I/O APIC, MSI or APIC timer, and SMP cannot start | `arch/x86_64/pic.c`, `lapic.c`, `kernel/acpi.c` |
| F5 | Medium | Only 32 exit statuses are kept; `waitpid` for an older program finds nothing | `kernel/process.c`: `exits[]` |
| F6 | Low | A kernel thread killed while it holds heap memory (but no mutex) leaks it: it is marked dead at once | `kernel/sched.c`: `sched_kill()` |
| F7 | Low | A finished program's address space and kernel stack are freed only when the next thread is spawned or killed | `kernel/sched.c`: `reap()` |
| F8 | Low | No stack protector in the kernel | `Makefile`: `-fno-stack-protector` |
| F9 | Low | The ACPI tables and the AML interpreter have not been checked against crafted firmware | `kernel/acpi.c`, `lib/aml.c` |
| F10 | Info | No access control at all: no users, no file permissions | design |

## Roadmap

Priorities: **P0** correctness and security, **P1** architectural
foundations, **P2** major capabilities, **P3** advanced features and
polish. Each item is a milestone of its own, built, tested in QEMU and
documented before the next starts.

### P0: correctness and security

1. **Bounded file reads (F1).** A `vfs_read(path, offset, buffer, size)`
   that reads only what is asked (FAT already reads at an offset), used by
   `read_file`.
2. **Kernel stack protector (F8).** `-fstack-protector-strong` with a
   `__stack_chk_fail` that panics, and a random guard from
   `kernel/random.c`; a fault test that smashes a stack.
3. **Exit statuses kept per process (F5)**, as part of P1's process
   structure if that comes first.

### P1: foundations

Dependencies are in brackets.

1. **Process structure** apart from the thread: parent, children, exit
   status kept until waited for, working directory (F2), address space,
   later file descriptors. [none]
2. **File descriptors and a stable system call ABI:** `open`, `read`,
   `write`, `close`, `lseek`, `dup`, `stat`, `readdir`, `chdir`, `getcwd`,
   numbered and documented in a `docs/SYSCALL_ABI.md`; the path-based calls
   kept for the existing programs. [1]
3. **Spawn and wait:** `spawn(path, argv, envp)` (or `fork` + `exec`) and
   `waitpid`, with exit statuses. [1]
4. **ACPI MADT, I/O APIC and the APIC timer** (F4), with the PICs kept as a
   fallback until the I/O APIC path passes the boot tests. [none]
5. **Interrupt-driven network cards and disk** (F3), on I/O APIC lines and
   then MSI. [4]
6. **Spinlocks, atomics and per-CPU data**, replacing "interrupts off" in
   the allocators and scheduler, still on one CPU. [none]
7. **IOMMU (Intel VT-d):** DMAR parsing, a page table per device, a
   `dma_alloc_pages(device, ...)` API used by e1000, virtio-net and AHCI,
   translation on only once all three use it; DMA faults reported. QEMU
   (`-device intel-iommu`) only, until tested on hardware. [none]

### P2: capabilities

1. **User-space shell and init:** `/sbin/init` starts `/bin/sh`; the
   kernel shell stays as a fallback until the user one does everything the
   boot test types. Pipes, redirection, background jobs, `$?`. [P1.1-3]
2. **User-space utilities**, moved one at a time from `kernel/shell.c`:
   `ls`, `cat`, `echo`, `cp`, `mv`, `rm`, `grep`, `ps`, `top`. [2.1]
3. **SMP:** AP start-up, per-CPU run queues, IPIs, TLB shootdowns; a
   stress test. [P1.4, P1.6]
4. **Sockets** for programs, then `httpd` and `wget` in user space. [P1.2]
5. **Memory:** `mmap`/`munmap` for anonymous memory, demand paging, then
   copy-on-write (with `fork`). [P1.1]
6. **Storage:** a block device interface with a request queue; ext2
   (read first), NVMe. A driver registry with PCI matching. [P1.5]
7. **Desktop in user space:** a framebuffer mapping and input events by
   system call; a window manager process. [P1.2, 2.1]

### P3: advanced

IPv6, TLS, USB (xHCI), audio, TCP congestion control (slow start, fast
retransmit), file permissions and users or capabilities, real-hardware
testing on a named set of machines.

## How the order was chosen

P0 items are small and close real holes. P1.1-3 come before anything in
user space, because every user-space service needs processes, file
descriptors and spawn/wait, and P1.4-6 come before SMP, because nothing
can run on a second CPU until the shared structures take spinlocks and
interrupts can be routed per CPU. The IOMMU depends on none of these and
none depend on it, so it can be done at any point.
