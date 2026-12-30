# Architecture

How AUREON OS is put together, as the source stands (checked against the
code in December 2026, not against older documents). For what is planned,
see [ROADMAP.md](ROADMAP.md).

## Overview

```
 UEFI firmware (OVMF in QEMU)
   └─ Limine bootloader ── loads the kernel ELF, the HHDM, the memory map,
        │                   the framebuffer, the RSDP, boot modules
        ▼
 ┌──────────────────────────────── ring 0: the kernel ────────────────────────────────┐
 │                                                                                     │
 │  In-kernel applications   kernel/ui/shell.c (shell, ~80 commands, pipes, scripts)      │
 │                           kernel/ui/desktop.c (framebuffer desktop)  kernel/ui/edit.c     │
 │                                                                                     │
 │  Services   kernel/fs/vfs.c, mount.c ── ramfs.c, procfs.c, devfs.c, lib/fs/fat.c, ext2.c              │
 │             kernel/net/net.c, kernel/net/tcp.c ── lib/net/net.c, dhcp.c, dns.c, http.c         │
 │             kernel/power/acpi.c ── lib/acpi/aml.c (battery, embedded controller)               │
 │             kernel/process/process.c, syscall.c, usercopy.c   kernel/random.c   console.c   │
 │                                                                                     │
 │  Core       kernel/sched/sched.c (threads, round robin, mutexes, kill)                    │
 │             mm/: pmm.c + page_bitmap.c, vmm.c + page_table.c + va_range.c,          │
 │                  heap.c + kheap.c                                                   │
 │             arch/x86_64/: gdt, tss, idt, exceptions, pic, lapic, irq,               │
 │                           context_switch.asm, isr_stubs.asm                         │
 │                                                                                     │
 │  Drivers    serial (uart16550), framebuffer + font + text grid, i8042 keyboard and  │
 │             mouse, PIT, RTC, PCI, AHCI (SATA), NVMe, e1000/e1000e, virtio-net       │
 └───────────────────────────────────── int 0x80 ──────────────────────────────────────┘
 ┌──────────────────────────────── ring 3: programs ───────────────────────────────────┐
 │  user/*/*.c: static ELF64, built into the kernel image, installed at boot:          │
 │  /sbin/init, /bin/sh, utilities (ls cat cp mv rm mkdir grep wc echo env ps top      │
 │  fetch ...), tests and games; user/lib/aureon.h is their system-call library        │
 └─────────────────────────────────────────────────────────────────────────────────────┘
```

`lib/` holds code with no hardware or kernel dependencies (parsers,
formatters, the FAT driver, packet building, the ELF checker). Each file
there is also compiled on the build machine and unit-tested under
AddressSanitizer and UBSan (`tests/unit/`).

## Subsystem inventory

Status: **Implemented** (works, and a test named in
[TESTING.md](TESTING.md) fails without it), **Partial** (works and is
tested, with the gaps named), **Experimental** (works in the tests, but
new and tested in one configuration only), **Missing**. Everything is
tested in QEMU only, never on real hardware.

| Subsystem | Files | Status |
|---|---|---|
| UEFI boot via Limine | `boot/`, `kernel/main.c` | Implemented; UEFI only, no BIOS boot |
| GDT, TSS, IDT, exceptions | `arch/x86_64/` | Implemented; IST stacks for #DF, NMI, #MC with guard pages |
| Physical memory | `mm/pmm.c`, `mm/page_bitmap.c` | Implemented: bitmap, single pages and contiguous runs, linear search |
| Virtual memory | `mm/vmm.c`, `mm/page_table.c`, `mm/va_range.c` | Implemented: kernel W^X, NX, guarded stacks and allocations, MMIO area, per-program address spaces |
| Kernel heap | `mm/heap.c`, `mm/kheap.c` | Implemented, with header checks and double-free detection |
| CPU protections | `kernel/main.c` | SMEP, SMAP and UMIP where the CPU has them |
| Interrupt controllers | `arch/x86_64/ioapic.c`, `lapic.c`, `pic.c`, `irq.c` | Partial: the I/O APIC for the ISA IRQs, from the MADT, with the 8259 PICs as fallback; the LAPIC timer as the tick; MSI for the e1000e and AHCI, MSI-X for virtio-net, NVMe and xHCI; every device interrupt goes to CPU 0 |
| ACPI | `kernel/power/acpi.c`, `lib/acpi/aml.c` | Partial: RSDP/XSDT, FADT, DSDT/SSDT and an AML interpreter for the battery; the MADT parsed and checked (`lib/acpi/madt.c`, unit test with a fuzz loop) and its I/O APICs and IRQ overrides used to route interrupts |
| Timer | `drivers/timer/pit.c` | Implemented: 100 Hz, from the LAPIC timer calibrated against the PIT (the PIT if `lapictimer=off`) |
| Scheduler and threads | `kernel/sched/sched.c` | Implemented on every CPU ([SMP_DESIGN.md](smp/SMP_DESIGN.md), [SMP_MILESTONE_2.md](smp/SMP_MILESTONE_2.md)): 64 threads in one table (identity and lifecycle, under its own lock), a run queue per CPU with its own lock, work stealing by CPUs with nothing to run, a current and an idle thread per CPU, round robin, 50 ms slices, sleep, wait queues (`kernel/sched/waitq.c`: no lost wake-ups; thread end, `wait`, pipes, keyboard and serial input), mutexes with owners, kill, pinning to a CPU, wake-up IPIs to idle CPUs, statistics in `/proc/sched`. No priorities |
| Wait queues | `kernel/sched/waitq.c`, `lib/wait_list.h` | Implemented: register, check, sleep unless woken (a per-thread wake-up flag set by `sched_wake()` and by kill requests), wake all or the oldest; used for thread end, `wait`, pipes, keyboard, mouse and serial input (COM1 on IRQ 4), AHCI completion, and the desktop's input loop; the network thread sleeps until a card's interrupt wakes it |
| SMP | `arch/x86_64/smp.c`, `smp_entry.asm` | Experimental (four CPUs in QEMU, `make test-smp`): APs started through Limine's MP request, each with its own stacks, TSS and LAPIC; per-CPU data by LAPIC id; IPIs (vector 0x33), TLB shootdowns for kernel pages, a stop on panic; boot stress test (`make test-smp`). Each AP runs threads and programs on its own LAPIC timer tick once the boot CPU's LAPIC timer is in use (with `lapictimer=off` they stay idle); device interrupts all go to CPU 0 |
| Processes | `kernel/process/process.c` | Partial: one thread per program, own address space; a process table keeps each program's working directory and its exit status until collected; parent/child (only the spawner can wait); 16 open files each |
| System calls | `kernel/process/syscall.c`, `kernel/process/usercopy.c` | Partial: 57 calls by `int 0x80` (see SYSCALL_ABI.md), every pointer checked; files and directories, `spawn` with an environment and standard I/O, `wait`, `kill`, pipes, `dup`, `mmap`/`munmap` with demand paging, TCP and UDP sockets; no `fork` or signals |
| ELF loading | `lib/elf.c`, `kernel/process/process.c` | Implemented: static ELF64, W^X segments, checked bounds |
| VFS | `kernel/fs/vfs.c` | Partial: one tree under one mutex: RAM, `/proc`, `/dev` and FAT or ext2 at `/disk`; an open file stays the one that was opened ([VFS_DESIGN.md](io/VFS_DESIGN.md)); mounts in a table (`kernel/fs/mount.c`), one operation table per file system (`vfs_ram.c`, `vfs_disk.c`, `vfs_made.c`); no common inodes, one disk |
| FAT | `lib/fs/fat.c` | Implemented: FAT12/16/32, long names, checker, crash-ordered writes; owners follow from the path (FAT keeps none) |
| Users | `kernel/process/users.c`, `lib/crypto/accounts.c`, checks in `kernel/fs/vfs.c` | Implemented: accounts, login, owners and permission bits; no groups (see SECURITY.md) |
| ext2 | `lib/fs/ext2.c` | Reading and writing (files, directories, holes, indirect blocks, owners and bits); mounted at `/disk` when the disk holds no FAT; links are not followed or made; no ext3/4 features |
| Block devices | `kernel/fs/block.c` | Implemented ([BLOCK_LAYER.md](io/BLOCK_LAYER.md), step 1): drivers register a named device (sector count, read and write); every request is range-checked there; the VFS mounts the first device at `/disk`. No request queue yet; one disk mounted |
| Block storage | `drivers/storage/ahci.c`, `nvme.c` | Partial: one AHCI port, completed by MSI (polled without it), restarted after a failed command, which is tried once more; one NVMe namespace, completed by MSI-X (or MSI, or polled); a one-page bounce buffer and one command at a time each; the file system flushes the disk's own cache; no request queue |
| PCI | `drivers/pci/` | Implemented ([PCI.md](hardware/PCI.md)): bus scan by port I/O, a driver table matched by ids or class, MSI and MSI-X; no hot-plug, no ECAM |
| Network cards | `drivers/net/` | Partial: e1000/e1000e and virtio-net behind `nic.c`; frames handled by the `net` thread, on the e1000e's MSI or virtio-net's MSI-X; the older 82540EM is polled every 10 ms |
| Network stack | `kernel/net/net.c`, `kernel/net/tcp.c`, `lib/` | Implemented in the kernel: ARP, IPv4, ICMP, UDP, TCP, DHCP, DNS, HTTP; see [NETWORKING.md](io/NETWORKING.md) |
| Console and shell | `kernel/ui/console.c`, `kernel/ui/shell.c` | Implemented in the kernel (the shell that boots, and the fallback) |
| User-space shell and init | `user/system/sh.c`, `user/system/init.c`, `user/utils/` | Implemented: `/sbin/init` starts `/bin/sh` (pipes, `<` `>` `>>`, `&`, `;`, quotes, variables, `$?`, built-ins); utilities in `/bin`. Typed as `sh` from the kernel shell, which still boots first |
| Desktop | `kernel/ui/desktop.c`, `drivers/video/` | Partial: in the kernel; one window of each kind, stacked, moved, resized, minimized and maximized; PS/2 mouse and vmmouse. A second one is a program, `user/system/desk.c`, on the screen it takes through `kernel/ui/screen.c`: terminals and the state of the system |
| Driver framework | `drivers/pci/pci.c` | Partial: a PCI driver is an entry in a table, matched by ids or class ([PCI.md](hardware/PCI.md)); no removal, no hot-plug; other devices are started by name from `kmain()` |
| USB | `drivers/usb/` | Partial ([USB.md](hardware/USB.md)): keyboards and mice on an xHCI controller's own ports; no hubs, no other devices |
| IOMMU | `drivers/pci/iommu.c`, `lib/acpi/dmar.c` | Implemented for Intel VT-d ([PCI.md](hardware/PCI.md#dma-isolation)): a page table per device; no interrupt remapping, no AMD-Vi |
| Tests | `tests/`, `Makefile`, `.github/workflows/ci.yml` | Host unit tests with sanitizers (47 suites), mtools interop, QEMU boot tests on two network cards, install, power, the PIC/PIT fallback, four CPUs, 22 fault-injection boots |

## Boot sequence

`kmain()` in `kernel/main.c`, in order: serial, GDT, TSS, IDT, the
PICs, the memory map, physical memory, the kernel's own page tables (W^X),
SMEP, SMAP, UMIP, guarded IST stacks, heap, framebuffer console; then, on the
guarded kernel stack: LAPIC, the other CPUs (started, then idle), reclaim
the bootloader's memory, PIT, scheduler, random source, keyboard, PCI,
AHCI, network card, DHCP, VFS and `/disk`, ACPI, the I/O APIC, the LAPIC
timer as the tick, the SMP self-test, threads on the other CPUs, the
battery, the network receiver thread, then the shell. See [BOOT_PROCESS.md](hardware/BOOT_PROCESS.md).

## Kernel and user space

Today the shell, the desktop, the text editor and every network service
run in the kernel, as kernel threads. Only the programs in `user/` run in
ring 3, through 57 system calls; among them a shell (`/bin/sh`, started by
`/sbin/init`) with pipes and redirection, and the basic file utilities. What keeps the rest in the kernel:

| To move to user space | Missing first |
|---|---|
| The shell that boots | `/bin/sh` exists; with line editing, history and completion, and Ctrl+C for a program in a terminal of `desk`; left: the same on the console, stopping and going on with a program, and the kernel shell's ~80 built-ins as programs |
| Utilities | The basic ones are in `/bin`; the kernel shell's own versions are still what it runs first |
| Network services | `httpd` is a program (`user/net/httpd.c`) and gives up every right it does not need; so is `udp`; `ping` and `nc` are programs too; left: `wget` (`fetch` does most of it), `host` |
| The desktop | `desk` is a program with windows, a terminal in each (`screen`, `draw`, `event`); its applications (files, text editor, calculator, calendar, tasks and monitor, settings) are in `user/apps`; left: the kernel desktop's network and system windows |

The order that keeps everything working: the process model and file
descriptors first, then a user-space shell next to the kernel one (the
kernel shell stays as a fallback), then utilities one at a time, then
sockets and the network services, then the desktop.

## Concurrency

Threads and programs run on every CPU (see [SMP_DESIGN.md](smp/SMP_DESIGN.md));
thread 0, the kernel shell and desktop, is pinned to CPU 0, where the
keyboard's interrupts go. Turning interrupts off keeps other threads off
this CPU only. Shared data is protected in one of three ways:

- **Spinlocks** (`lib/spinlock.h`, ticket locks, taken with interrupts off
  through `arch/x86_64/spinlock.h`): the scheduler's thread table, the
  process table, console output, the page allocator, the heap, the address
  spaces, each pipe, the TLB shootdown. A lock remembers its holder's CPU,
  so taking it twice on one CPU panics with its name (`lock-twice`); a CPU
  waiting for one answers TLB shootdowns meanwhile, because the holder may
  be waiting for that answer. The scheduler's lock is held across a
  context switch and let go by the thread switched to. Order: process
  table, then scheduler, then heap, vmm, pmm; the console's is innermost,
  and a panic, or an exception on the CPU that holds it, writes without it.
- **Mutexes** (`kernel/sched/sched.c`) with an owner for longer ones that may
  sleep: the VFS tree, the network stack.

Left for later milestones: device interrupts spread
over CPUs, threads per process (see [SMP_DESIGN.md](smp/SMP_DESIGN.md)).

## Further reading

[BOOT_PROCESS.md](hardware/BOOT_PROCESS.md), [INTERRUPTS.md](hardware/INTERRUPTS.md),
[MEMORY.md](memory/MEMORY.md), [VIRTUAL_MEMORY.md](memory/VIRTUAL_MEMORY.md),
[HEAP.md](memory/HEAP.md), [NETWORKING.md](io/NETWORKING.md),
[SECURITY.md](SECURITY.md), [TESTING.md](TESTING.md),
[SHELL.md](SHELL.md).
