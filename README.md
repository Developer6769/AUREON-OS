# AUREON OS

[![CI](https://github.com/Developer6769/AUREON-OS/actions/workflows/ci.yml/badge.svg)](https://github.com/Developer6769/AUREON-OS/actions/workflows/ci.yml)

An experimental 64-bit operating system for x86_64, written from scratch in C17
and assembly. It boots through UEFI using the Limine bootloader and is
developed and tested in QEMU.

![The AUREON OS desktop: overlapping windows (Files, Monitor, Tasks) over an aurora wallpaper, the taskbar, and the clock and weather widgets](docs/desktop.png)

Type `desktop` in the shell for the graphical desktop: icons for the
terminal, files, editor, notes, system and network information, a live
monitor, a task manager, the calendar, themes, an About screen, restart and
shut down, and the games, chosen with the arrow keys and Enter or with the
mouse (click to select, double-click to open), with a clock widget (click it
for the calendar) and a weather widget. Windows overlap; drag one by its
title bar, resize it by its corner, or use the taskbar. On the keyboard: Tab
is the next window, 1-9 the taskbar's, 0 the icons, M minimizes, F fills the
screen, Esc closes, and from the icons Esc goes back to the shell. In QEMU's
window, click once to hand it the mouse; Ctrl+Alt+G takes it back.

## Try it without building

Every commit to `main` that passes the tests is published as a ready-made
ISO: **[download `aureon-os.iso` from the latest release](https://github.com/Developer6769/AUREON-OS/releases/latest)**
(`aureon-os.iso.sha256` next to it is its checksum). AUREON OS boots
through UEFI, so the virtual machine needs UEFI firmware; the commands below
include it. Give it 256 MB of memory or more.

**QEMU on Windows** ([installer](https://qemu.weilnetz.de/w64/); it comes
with the UEFI firmware), in PowerShell from the folder with the ISO:

```powershell
& "C:\Program Files\qemu\qemu-system-x86_64.exe" -machine q35 -m 256M `
  -drive "if=pflash,format=raw,readonly=on,file=C:\Program Files\qemu\share\edk2-x86_64-code.fd" `
  -cdrom aureon-os.iso
```

**QEMU on Linux** (`sudo apt install qemu-system-x86 ovmf` on Debian or
Ubuntu):

```bash
qemu-system-x86_64 -machine q35 -m 256M \
  -drive if=pflash,format=raw,readonly=on,file=/usr/share/OVMF/OVMF_CODE_4M.fd \
  -cdrom aureon-os.iso
```

Other distributions keep the firmware elsewhere, for example
`/usr/share/edk2/x64/OVMF_CODE.4m.fd` on Arch or
`/usr/share/edk2/ovmf/OVMF_CODE.fd` on Fedora.

**QEMU on macOS** (`brew install qemu`):

```bash
qemu-system-x86_64 -machine q35 -m 256M \
  -drive if=pflash,format=raw,readonly=on,file="$(brew --prefix qemu)/share/qemu/edk2-x86_64-code.fd" \
  -cdrom aureon-os.iso
```

A window opens with the shell: type `help` for the commands, or `worm` for
a game, or `starfall` for another. The network works out of the box (try `host example.com`). To keep
files across reboots, make a disk image (`qemu-img create -f raw disk.img
64M`), add it with `-drive if=none,format=raw,id=disk0,file=disk.img
-device ide-hd,drive=disk0,bus=ide.0`, and type `format disk` once in
AUREON OS: the disk is then at `/disk`.

**VirtualBox** (tested less than QEMU): create a virtual machine of type
*Other*, version *Other/Unknown (64-bit)*, with 256 MB of memory; under
*Settings > System* tick *Enable EFI*; under *Settings > Storage* put
`aureon-os.iso` in the optical drive. Its default network card (Intel
PRO/1000 MT) and SATA controller are ones AUREON OS drives.

To build it yourself instead, see [Quick start](#quick-start).

## Status

**Milestones 0.1 to 0.10 are complete, and networking from 0.11; the
rest of hardening is next** (see the
[roadmap](#roadmap) and [docs/ROADMAP.md](docs/ROADMAP.md)). AUREON OS boots through UEFI
firmware and Limine into its own C kernel, which:

- initializes the COM1 serial port, with a loopback self-test;
- prints its name and version;
- verifies that the bootloader accepted the Limine boot protocol revision it
  requested;
- reads the kernel command line from Limine and logs it;
- installs its own GDT (kernel and user segments) and verifies, by reading
  the CPU's segment registers back, that it is in effect;
- installs a TSS with dedicated stacks for the double fault, NMI and machine
  check handlers, and confirms that the CPU accepted it;
- installs an IDT with handlers for all 32 CPU exceptions and 17 hardware
  interrupts, then tests the whole exception path with a breakpoint that
  must return with every register intact;
- reports any other exception with its name, error code and full register
  dump, then panics;
- reads the physical memory map and the higher-half direct map offset from
  Limine, and logs every memory region;
- sets up a physical page allocator (a bitmap over all RAM) and tests it by
  allocating, writing, verifying and freeing two pages;
- builds its own page tables, with the kernel mapped W^X (code read-only,
  data non-executable), checks they map everything it uses, switches to them
  and tests a mapping; turns on SMEP and SMAP, so the kernel cannot run
  code in user pages, nor read or write them except in its checked copies
  for system calls, where the processor has them;
- moves onto its own 64 KiB stack, and its exception (IST) stacks onto
  mapped ones, each with an unmapped guard page below it;
- frees all the memory the bootloader used (42 MB in QEMU);
- allocates kernel memory at fresh address ranges, each with a guard page,
  and tests allocating, freeing and reusing a range;
- sets up a kernel heap (`kmalloc`/`kfree`) that catches double frees, bad
  pointers and overwritten block headers, and tests it;
- moves the legacy PICs' interrupts off the exception vectors, puts the local
  APIC in virtual wire mode, starts a 100 Hz PIT timer and checks, with
  interrupts enabled, that it ticks; then, from the ACPI MADT, routes the
  ISA interrupts through the I/O APIC with the PICs masked, and hands the
  tick to the LAPIC timer, calibrated against the PIT;
- runs kernel threads, each on a guarded stack, under a preemptive
  round-robin scheduler with a 50 ms time slice, and tests it at boot with
  two threads that sleep, get preempted and exit, and with a thread
  killed while it holds a lock, which must end only once it lets go;
- runs user programs in ring 3: static ELF64 executables (built from
  `user/*.c` into the kernel and installed in `/bin`), each in its own
  address space with W^X segments and a 64 KiB stack, talking to the
  kernel through `int 0x80` system calls (`exit`, `write`, `read_key`,
  `poll_key`, `sleep`, `time`, `getpid`, `yield`, `read_file`,
  `write_file`, `append_file`, `list`, `clear`, `move_cursor`,
  `screen_size`, `spawn`, `wait`, and the file descriptor calls `open`,
  `close`, `read`, `write_fd`, `seek`, plus `chdir`, `getcwd` and `stat`:
  25 in all, see docs/SYSCALL_ABI.md) whose pointers are checked; a fault
  in a program ends only that program, and Ctrl+C or `kill` stops one (on its way back to user
  mode, never in the middle of a system call). Type a program's name or path to run
  it, with `&` to run it in the background: the games `starfall` (steer
  your ship, catch the stars, dodge the rocks; the best score is kept) and
  `worm` (steer a growing worm to the food), `life` (Conway's Game of Life,
  animated), `tree` (a directory and everything under it),
  `note` (keeps notes in `/home/notes.txt`), `hello`, `spin`, `churn`
  (writes and reads a file until stopped), `fault`;
- finds the network card (Intel e1000/e1000e or virtio-net), gets an address by DHCP, and
  speaks ARP, IPv4, ICMP, UDP, DNS and TCP: `ping` a host by name or
  address, look names up with `host`, download files over HTTP with
  `wget` (into memory or onto the disk), serve files with `httpd`, and
  send and receive raw UDP and TCP with `udp-send`, `udp-listen` and `nc`;
- draws a graphical desktop (`desktop`) with pixel-art icons and windows
  that overlap, move, resize, minimize and maximize: Files (browse, open,
  delete), System, Network, Monitor (two minutes of processor, memory and
  network graphs), Tasks (each thread's CPU use, and ending one), Calendar
  and Themes (five, kept in `/home/theme.txt`); a clock
  widget and a weather widget (from wttr.in over plain HTTP, for the place
  the network address is in: on opening, every 30 minutes, and on W or a
  click), and
  a mouse pointer (PS/2 mouse on IRQ 12);
- sets up the PS/2 keyboard on IRQ 1 and the framebuffer, and once boot is
  done starts a shell of 81 commands (`help`, `echo`, `version`, `uptime`,
  `mem`, `stats`, `pci`, `cpu`, `date`, `history`, `clear`, `about`,
  `reboot`, `shutdown`, and the file commands `ls`, `cd`, `pwd`, `mkdir`,
  `touch`, `cat`, `write`, `append`, `cp`, `mv`, `rm` over one tree: a
  filesystem in memory with the SATA disk's FAT12, FAT16 or FAT32 volume
  (long file names, readable by mtools and other systems) mounted at
  `/disk`, or, on a disk without FAT, its ext2 volume, read-only (ext2
  revision 0/1, 1-4 KiB blocks; no extents, so not ext3/ext4 with a
  journal or extents); `disk`, `mount`, `umount`, `mounts`, `format disk`, `df` and
  `checkfs` (finds lost clusters, broken and cross-linked chains; `-f`
  frees lost clusters) for the disk; `install`, which copies the running
  system onto the disk so it boots by itself, without the ISO; the text tools `head`,
  `tail`, `wc`, `grep`, `sort`, `uniq`, `nl`, `rev`, `tee`, `seq`, `find`,
  `hexdump`, `crc32`, `sha256` and `base64`; `/proc`, live read-only files
  about the system (`version`, `uptime`, `meminfo`, `cpuinfo`, `threads`,
  `net`, `arp`, `tcp`) and `/dev` (`null`, `zero`, `random`, `console`);
  `top`, a live view of the threads' CPU use; `netstat`; `neofetch`;
  `time` to time a command; `which`; `waitpid` and `$?` for programs'
  exit statuses; `alias`/`unalias` for short names; `rmdir` and `rename`;
  the clock in local time (`timezone`: Europe/Sofia by default, with
  summer time; `london`, `utc`, `+5:30` and so on, kept on the disk); `calc`, an integer calculator with C's operators;
  `run` for shell scripts (with `$1`...`$9`) and `set`/`unset` for
  variables (`$NAME`, `${NAME}`); the network commands `ifconfig`,
  `ping`, `host`, `wget` and `httpd`, a web server for files and
  directory listings;
  `edit`, a full-screen text editor, and the thread commands `ps`, `kill`,
  `sleep`, `primes`; a trailing `&` runs a command in a background thread)
  with line editing, history, Tab completion of commands and file names,
  colors (ANSI escape codes, which programs can use too; `color` picks
  the text color) and
  scrollback with PageUp/PageDown or the mouse wheel, sleeping between keys. Wildcards (`*`, `?`,
  `[a-z]`) in arguments become the matching names; pipes join commands
  (`sort fruit | uniq -c | head -n 3`: each command's output becomes the
  next one's file); `>` and `>>` save output to a file. The shell also
  reads keys typed on the serial port, so `make run` works from a
  terminal. From the
  framebuffer's setup on, all output appears on screen as well as on the
  serial port: under a title bar with a live clock, message tags in blue,
  the prompt in green, exception reports and panics in red.

Serial output from QEMU (abridged, and from an earlier version: the
boot test in `tests/integration/boot_test.py` has the current lines):

```
AUREON OS 0.1.0-dev
[boot] Limine base revision 6 accepted
[boot] command line: ""
[gdt] loaded: cs=0x08 ds=0x10 es=0x10 fs=0x10 gs=0x10 ss=0x10
[tss] loaded: tr=0x28 type=busy
[idt] loaded: 32 exception gates, 17 IRQ gates, limit=0x0fff
[pic] IRQ 0-15 remapped to vectors 0x20-0x2f, all masked
[idt] self-test: int3 handled, execution resumed, registers preserved
[boot] HHDM offset 0xffff800000000000
[memmap] 0x0000000000000000-0x0000000000000fff 4 KiB bootloader-reclaimable
[memmap] 0x0000000000001000-0x000000000009ffff 636 KiB usable
...                                   (31 regions in QEMU with 256 MiB)
[memmap] 31 regions, usable 213264 KiB
[pmm] tracking 65268 pages, bitmap 8 KiB at 0x0000000000001000, free 213256 KiB
[pmm] self-test: 2 pages allocated, written, verified and freed
[vmm] switched to kernel page tables, cr3=0x0000000000003000
[vmm] kernel image 100 KiB mapped W^X, HHDM 65312 pages, 134 page tables, NX on
[vmm] self-test: CR3 in use, sections W^X, page mapped, written, read back and unmapped
[vmm] allocator self-test: 3 pages at 0xffffd00000001000 zeroed, guarded, written, freed and reused
[tss] IST stacks moved to guarded mappings: 0xffffe00000025000 0xffffe00000045000 0xffffe00000065000
[heap] self-test: blocks of 24 to 100000 bytes written, checked and freed, large chunk returned, 64 KiB kept
[fb] 1280x800, 32 bpp: text console of 104x41 cells, 12x18 pixels each, at (12, 36)
[vmm] running on the kernel stack 0xffffe00000001000-0xffffe00000011000, guard page below
[pmm] reclaimed 42408 KiB of bootloader memory from 8 regions, free 254916 KiB
[lapic] registers at 0x00000000fee00000 mapped at 0xffffd800003ea000, virtual wire mode: LINT0 ExtINT, LINT1 NMI
[pit] channel 0 at 100 Hz: divisor 11932, tick 10000151 ns, IRQ 0 unmasked
[pit] self-test: 10 ticks received with interrupts enabled
[kbd] PS/2 keyboard on IRQ 1: scanning enabled, scancode set 1, US layout
[pci] 6 functions found
[pci]   00:00.0 8086:29c0 host bridge
[pci]   00:01.0 1234:1111 VGA controller
[pci]   00:02.0 8086:10d3 Ethernet controller
[pci]   00:1f.0 8086:2918 ISA bridge
[pci]   00:1f.2 8086:2922 SATA controller
[pci]   00:1f.3 8086:2930 SMBus controller
[boot] early initialization complete
[shell] AUREON OS shell; type 'help' for commands
aureon> uptime
up 8.61 s (861 timer ticks)
```

This is verified automatically on every push: CI runs host-side unit tests,
builds the kernel and boots it in QEMU, typing a session of shell commands on
its virtual keyboard and checking their output, both on serial and on
screen (read back from a screenshot, title bar included). It types
`shutdown` and `reboot` in two more boots and checks that QEMU exits. It
also boots it twenty-one more
times with `selftest=<case>` on the command line, which makes the kernel
deliberately trigger a divide error, invalid opcode, general protection
fault, page fault, double fault, a double free of a physical page, a write
to its own code, a jump into its data, an overflow of the kernel stack or
the double fault stack, a write into an allocation's guard page, a bad free
of kernel memory, a heap double free, bad free or overflow, an interrupt
with no handler, a fault inside the screen drawing code, or an unlock of a
mutex the thread does not hold, a call from the kernel into a user page
(refused by SMEP), or a read of a user page outside the checked copies
(refused by SMAP), and checks each
report and panic on serial and on screen (see
[docs/TESTING.md](docs/TESTING.md)).

An exception report or panic looks like this on screen, in red after the
boot log:

```
[selftest] triggering fault-de

[exception] #DE Divide Error (vector 0x00)
[exception] error=0x0000000000000000
...
[panic] KERNEL PANIC: unhandled CPU exception
[panic] system halted
```

### Known limitations

- Tested only in QEMU (q35 + OVMF). Not tested on real hardware.
- UEFI boot only; legacy BIOS boot is not supported.
- A CPU exception in a program ends that program; any other exception
  except the breakpoint is reported and the kernel panics.
- Hardware interrupts reach the CPU through the I/O APIC (the legacy PICs
  only as a fallback), and the tick comes from the LAPIC timer. The e1000e
  network card and the AHCI disk controller signal with MSI; other network
  cards (virtio-net: MSI-X only) are polled every 10 ms. The keyboard is
  PS/2 only, US layout.
- The other CPUs start (up to 16, through Limine) and run threads and
  programs, each on its own LAPIC timer tick and run queue, with work
  stealing (tested on 2, 4, 8 and 16 CPUs in QEMU only); the kernel shell
  and desktop stay on CPU 0, which takes every device interrupt. At most 16
  threads. Waiting (for a program, a pipe, a key) sleeps on wait queues
  until woken, without polling.
- The shell, the desktop and the network services run in the kernel; only
  the programs in `user/` run in user mode, with 39 system calls (`spawn` with
  an environment, `wait`, `kill`, pipes, `mmap` with demand paging, TCP
  sockets, standard input and output, open
  files with `dup`, `readdir` and `write_at`; no `fork` or `exec`). A shell
  in user space, `/bin/sh` (pipes, `<` `>` `>>`, `&`, `$?`, variables), is
  started by typing `/sbin/init` or `sh` at the kernel shell (which is what
  boots; init is not started automatically), with `echo`, `cat`, `ls`, `cp`,
  `mv`, `rm`, `mkdir`, `grep`, `wc`, `ps`, `top` and `fetch` (HTTP) in
  `/bin`; see
  docs/SYSCALL_ABI.md).
- No users or file permissions; no IOMMU.
- The exception (IST) stacks get guard pages only once the kernel's page
  tables are in use; during early boot they are unguarded.
- See [docs/ROADMAP.md](docs/ROADMAP.md) for the open audit findings.

## Quick start

Requires Linux or WSL2 (Ubuntu 24.04). See [docs/BUILDING.md](docs/BUILDING.md)
for the full setup.

```bash
make          # build build/aureon-os.iso (fetches Limine on first run)
make run      # boot in QEMU; serial output appears in the terminal (Ctrl-A X quits)
make run-gui  # the same, with a window: type there to use the shell
make test     # boot in QEMU and verify the expected serial output
make test-power   # boot, type shutdown or reboot, verify QEMU exits
make test-fallback # boot on the PICs and the PIT, the fallbacks of the APICs
make test-smp      # boot on four CPUs: stress, TLB shootdown, threads and programs on all
make test-faults  # boot with each deliberate CPU fault, verify the reports
make test-virtio  # the network on a virtio-net card
make test-install # install on a blank disk, then boot that disk alone
make tools    # build/tools/mkfs-aureon and fsck-aureon, for disk images on the PC
```

`mkfs-aureon disk.img [label]` formats an image file as FAT32 the way
`format disk` does, and `fsck-aureon [-f] disk.img` checks a FAT12/16/32
image the way `checkfs` does, both with the OS's own FAT code.

## Source layout

| Path | Contents |
|------|----------|
| `boot/` | Limine bootloader configuration |
| `arch/x86_64/` | Linker script, GDT, TSS, IDT, exception and IRQ entry and dispatch, PICs, local and I/O APICs, SMP start-up and IPIs, spinlocks, context switch, CPU control |
| `kernel/` | Entry point, scheduler, processes and system calls, VFS with `/proc` and `/dev`, network stack, ACPI, random numbers, console, the kernel shell, desktop and editor, self-tests |
| `mm/` | Memory map, page bitmap, physical memory manager, page tables, virtual memory manager, kernel heap |
| `drivers/serial/` | 16550 UART (COM1) driver |
| `drivers/timer/` | 8254 PIT driver |
| `drivers/input/` | i8042 PS/2 controller, keyboard driver, scancode decoder |
| `drivers/pci/` | PCI bus scan through the configuration ports, class names, MSI |
| `drivers/net/`, `drivers/storage/`, `drivers/rtc/` | e1000/e1000e and virtio-net, AHCI (SATA), the CMOS clock |
| `drivers/video/` | Framebuffer, bitmap font, text grid and the text console on screen |
| `lib/` | Code with no hardware dependencies, unit-tested on the host: string and number helpers, line editor, ELF checker, FAT and ext2, RAM filesystem, packet and protocol parsers, AML interpreter, SHA-256, ChaCha20, spinlocks |
| `user/` | The programs that run in ring 3 (`init`, `sh`, utilities, tests, games) and `aureon.h`, their system-call library |
| `tests/unit/` | Host-side unit tests |
| `tests/integration/` | QEMU boot and fault-injection tests |
| `tools/` | Development scripts |
| `.github/workflows/` | CI pipeline |
| `docs/` | Design and build documentation |

## Documentation

- [Architecture](docs/ARCHITECTURE.md)
- [Audit and roadmap](docs/ROADMAP.md), [engineering audit](docs/ENGINEERING_AUDIT.md)
- [System calls](docs/SYSCALL_ABI.md)
- [SMP design](docs/SMP_DESIGN.md)
- [Building](docs/BUILDING.md)
- [Boot process](docs/BOOT_PROCESS.md)
- [Descriptor tables and interrupts](docs/INTERRUPTS.md)
- [Physical memory](docs/MEMORY.md)
- [Virtual memory](docs/VIRTUAL_MEMORY.md)
- [Kernel heap](docs/HEAP.md)
- [Timer](docs/TIMER.md)
- [Keyboard](docs/KEYBOARD.md)
- [PCI](docs/PCI.md)
- [Networking](docs/NETWORKING.md)
- [Security](docs/SECURITY.md)
- [Shell](docs/SHELL.md)
- [Framebuffer text output](docs/FRAMEBUFFER.md)
- [Testing](docs/TESTING.md)

## Roadmap

| Milestone | Scope | Status |
|-----------|-------|--------|
| 0.1 | First boot, serial output | **Done** |
| 0.2 | GDT, IDT, exception handling | **Done** |
| 0.3 | Physical memory manager | **Done** (single pages and contiguous runs) |
| 0.4 | Virtual memory, paging | **Done** (kernel page tables, W^X, guarded stacks, kernel address allocator, MMIO mappings) |
| 0.5 | Kernel heap | **Done** (`kmalloc`/`kzalloc`/`kfree` with corruption checks) |
| 0.6 | Timer, framebuffer, keyboard, PCI | Done (PIC, LAPIC virtual wire, IRQ dispatch, PIT timer, PS/2 keyboard, framebuffer text console, PCI bus scan, kernel shell with line editing and completion) |
| 0.7 | Threads, scheduler, synchronization | **Done** (preemptive round robin, sleep, kill that never ends a thread holding a lock, background jobs) |
| 0.8 | User mode, system calls | **Done** (ELF64 programs in ring 3 with their own address spaces, `int 0x80`) |
| 0.9 | VFS, filesystems, disk | **Done** (RAM filesystem, AHCI SATA driver, FAT12/16/32 with long names at `/disk`, checkfs, install) |
| 0.10 | Init, shell, utilities | **Done** in user space (`/sbin/init`, `/bin/sh`, `ls cat cp mv rm mkdir grep wc echo env ps top fetch`); the kernel shell still boots first |
| 0.12 | SMP | **Experimental**: threads and programs on every CPU (four and eight in QEMU, `make test-smp`, `make test-smp8`); a run queue per CPU with work stealing; device interrupts on CPU 0 |
| 0.13 | Storage and memory | ext2 read-only **done**; `mmap` with demand paging **done**; ext2 writes, block layer, NVMe planned |
| 0.11 | Networking, hardening | Networking **done** (e1000, virtio-net, ARP, IPv4, ICMP, UDP, DHCP, DNS, TCP client and server, HTTP); hardening **in progress** (SMEP, SMAP, W^X programs, checked user copies, crash-ordered FAT writes done; see [docs/ROADMAP.md](docs/ROADMAP.md)) |
| 1.0 | Experimental release | Planned |

## License

AUREON OS is released under the [MIT License](LICENSE).

Third-party components fetched at build time keep their own licenses:
Limine (BSD-2-Clause) and limine-protocol (0BSD). They are not part of this
repository.
