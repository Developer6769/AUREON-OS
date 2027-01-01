# AUREON OS

[![CI](https://github.com/Developer6769/AUREON-OS/actions/workflows/ci.yml/badge.svg)](https://github.com/Developer6769/AUREON-OS/actions/workflows/ci.yml)
[![License: all rights reserved](https://img.shields.io/badge/license-all%20rights%20reserved-red.svg)](LICENSE)

A 64-bit operating system for x86_64, written from scratch in C17 and
assembly: its own kernel, drivers, filesystems, TCP/IP stack, shell, games and
graphical desktop. It boots through UEFI with the Limine bootloader.

**[Download the ISO](https://github.com/Developer6769/AUREON-OS/releases/latest)** ·
[Try it in QEMU](#try-it-without-building) ·
[Build it](#build-it-yourself) ·
[Documentation](#documentation)

![The desktop: Task Manager with its graphs over Files and a terminal, icons at the left, the time and the weather at the right, and an aurora wallpaper](docs/screenshots/desk.png)

> AUREON OS is experimental. It is developed and tested in QEMU, not on real
> hardware, and it is young: do not trust it with secrets.

## Screenshots

| | |
|:---:|:---:|
| ![Files on the left half of the screen, Notepad and Calculator in the quarters on the right](docs/screenshots/desk-apps.png)<br>**Side by side:** windows on halves and quarters of the screen | ![Start, open under the bar at the top: a search box and the programs](docs/screenshots/desk-start.png)<br>**Start:** finds programs by name |
| ![Notepad with a chosen line and the menu of the right mouse button: Cut, Copy, Paste, Choose all](docs/screenshots/desk-menu.png)<br>**Menus, copy and paste:** the right button, or Ctrl+C and Ctrl+V | ![The locked screen: the time and the date over the aurora, and the user's name](docs/screenshots/desk-lock.png)<br>**Locked:** Windows+L |
| ![Writer with a title, bold, slanted and underlined text and a list](docs/screenshots/desk-writer.png)<br>**Writer:** letters with headings and lists, saved as Markdown | ![Slides: three small slides at the left, the second one large](docs/screenshots/desk-slides.png)<br>**Slides:** a talk, written and shown |
| ![Sheets with fruit by month and a column chart of it](docs/screenshots/desk-charts.png)<br>**Charts in Sheets:** columns, lines and pies, drawn anew when a number changes | ![Settings over the desktop in the pink Rose theme, with small pictures of the five themes](docs/screenshots/desk-settings.png)<br>**Settings:** five color themes |
| ![Sheets with a small price list, its totals and their sum](docs/screenshots/desk-sheets.png)<br>**Sheets:** a spreadsheet with formulas, saved as CSV | ![The older desktop: the Files, Calendar and Monitor windows on an aurora wallpaper](docs/screenshots/desktop.png)<br>**`desktop`:** the older one, in the kernel |
| ![The shell after neofetch, a pipeline, a calculation, a ping and a SHA-256 sum](docs/screenshots/shell.png)<br>**The kernel's shell:** pipes, wildcards, history, Tab completion | ![The older desktop with all its icons in the blue Ocean theme, the Themes window open](docs/screenshots/theme-ocean.png)<br>**Ocean**, one of the older desktop's five themes |
| ![The older desktop in the orange Sunset theme](docs/screenshots/theme-sunset.png)<br>**Sunset** | ![The older desktop in the pink Rose theme](docs/screenshots/theme-rose.png)<br>**Rose** |
| ![The game Starfall: a ship under falling stars and rocks](docs/screenshots/starfall.png)<br>**Starfall:** catch the stars, dodge the rocks | ![Conway's Game of Life filling the screen](docs/screenshots/life.png)<br>**Life:** Conway's cells, animated |
| ![A page fault reported in red with every register, then a kernel panic](docs/screenshots/crash.png)<br>**A crash, on purpose:** the tests trigger 23 kinds of fault and check each report | ![The shell in a terminal: files found with a wildcard, a name finished with Tab, a program ended with Ctrl+C, one in the background](docs/screenshots/desk-shell.png)<br>**The shell in a terminal:** history, Tab, wildcards, `&&`, and Ctrl+C ends what runs |
| ![The Tasks window listing four threads, one at 92% of the processor, over the System window](docs/screenshots/tasks.png)<br>**Its task manager:** what runs, its CPU use, and ending it | |

## What is inside

| Area | Highlights |
|------|------------|
| **Kernel** | Preemptive scheduler on up to 16 CPUs with a run queue each and work stealing, wait queues, W^X page tables, guarded stacks, SMEP and SMAP |
| **Programs** | 49 ELF programs in ring 3, each in its own address space, on 57 system calls: pipes, `spawn`, `mmap` with demand paging, TCP and UDP sockets |
| **Users** | Accounts with salted, slow-hashed passwords, a login prompt, a private home on the disk, and an owner and permissions on every file, checked in the kernel for commands and programs alike |
| **Storage** | AHCI (SATA) and NVMe drivers; FAT12/16/32 with long names, written in crash-safe order; ext2, written in such an order too; `/proc` and `/dev`; installs itself to disk |
| **Network** | e1000 and virtio-net; ARP, IPv4, ICMP, UDP, DHCP, DNS; TCP with congestion control and fast retransmit; HTTP client and server |
| **Desktop** | `desk`, a program in ring 3: icons, a bar with the open windows, Start with search, windows that snap to halves and quarters, Alt+Tab, copy and paste, menus, notifications, a locked screen, five color themes, clock and weather; Files, Notepad, Writer, Sheets, Slides, Calculator, Task Manager with a monitor, Calendar, Settings, Paint and terminals, each a program of its own |
| **Older desktop** | `desktop`, in the kernel: file manager, live monitor, task manager, calculator, calendar, themes, clock and weather |
| **Shell** | 85 commands, scripts, variables, pipes and background jobs, plus a full-screen text editor |
| **Tests** | 62 unit test programs, and a QEMU session of over 900 checked lines typed on a virtual keyboard and read back from the screen |

The whole list, with a boot log, is in [Features in detail](docs/FEATURES.md).

## Try it without building

Every commit to `main` that passes the tests is published in the
**[latest release](https://github.com/Developer6769/AUREON-OS/releases/latest)**.

> The copyright holder permits anyone to download the official AUREON OS releases and run them, unmodified and free of charge, for personal and educational use. All other rights stay reserved under the [LICENSE](LICENSE).

**Windows**

1. Install [QEMU](https://qemu.weilnetz.de/w64/), a free virtual machine. In
   PowerShell: `winget install --id SoftwareFreedomConservancy.QEMU`
2. Download `aureon-os-windows.zip` from the release and extract all of it.
3. Start `run-aureon-os.cmd`. Windows may warn that it comes from an unknown
   publisher, since it is not signed; it is a short text file you can read
   first, in [tools/windows](tools/windows/run-aureon-os.cmd).

**Linux, macOS, VirtualBox:** download `aureon-os.iso` and see below. AUREON OS
boots through UEFI, so the virtual machine needs UEFI firmware; the commands
include it. Give it 256 MB of memory or more.

### Is it safe?

- **In a virtual machine, as above, yes for your files:** AUREON OS sees only
  the disk image the virtual machine gives it, not your disks. It can reach
  the network, as any program can.
- **Do not start it on a real PC with anything on its disk.** It has not been
  tested on real hardware. `format disk` refuses a disk that is not empty
  unless told `erase`, but this is experimental software.
- **Do not keep secrets or your only copy of anything in it.**
- **To check a download**, compare its SHA-256 with the `.sha256` file beside
  it: `Get-FileHash aureon-os-windows.zip` in PowerShell, or `sha256sum -c
  aureon-os.iso.sha256` on Linux.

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

A window opens with the shell. Try `desk`, `desktop`, `neofetch`, `starfall`, or
`help` for every command. The network works out of the box (try
`host example.com`). On a desktop, click once to hand QEMU the mouse;
Ctrl+Alt+G takes it back.

**Keeping files:** everything lives in memory unless there is a disk. To keep
files across reboots, make a disk image (`qemu-img create -f raw disk.img
64M`), add it with `-drive if=none,format=raw,id=disk0,file=disk.img
-device ide-hd,drive=disk0,bus=ide.0`, and type `format disk` once in
AUREON OS: the disk is then at `/disk`.

**VirtualBox** (tested less than QEMU): create a virtual machine of type
*Other*, version *Other/Unknown (64-bit)*, with 256 MB of memory; under
*Settings > System* tick *Enable EFI*; under *Settings > Storage* put
`aureon-os.iso` in the optical drive. Its default network card (Intel
PRO/1000 MT) and SATA controller are ones AUREON OS drives.

To build it yourself instead, see [Build it yourself](#build-it-yourself).

## Using the desktop

Type `desk` in the shell. A double click opens an icon. The bar at the top has
Start (click *AUREON OS*) and the open programs. A window moves by its title and
resizes by any edge, and dropped at the screen's edge it takes that half, that
quarter, or all of it. The colors are chosen in Settings. The right button opens
a menu on the desktop, an icon, a title, a terminal, and in Files and Notepad.
The panels at the right open the calendar and fetch the weather.

| Key | What it does |
|-----|--------------|
| Windows key | Start: type a program's name, Enter opens it |
| Arrows, Enter | Choose an icon and open it, while no window is in front |
| Windows+E, Windows+I | Files, Settings |
| Windows+arrow | Put the window on a half or a quarter, fill the screen, restore, minimize |
| Windows+D | Show the desktop, and the windows again |
| Alt+Tab, Alt+F4 | Choose a window, close it |
| Ctrl+T, Ctrl+N, Ctrl+W | A terminal, the next window, close (the applications keep their Ctrl keys for themselves) |
| Ctrl+Q | Back to the shell (or *Leave the desktop*, under Start's power button) |
| Ctrl+C, Ctrl+X, Ctrl+V | Copy, cut, paste: text in Notepad, any text field and Calculator, files in Files; Ctrl+V types into a terminal |
| Up, Tab, Ctrl+C in a terminal | The line before, finish a name, end the program that runs (`help` lists the rest) |
| Shift+arrows, Ctrl+A | Choose text in Notepad, Writer and Slides or cells in Sheets, all of it |
| Ctrl+Z, Ctrl+E | In Sheets: take back, change a cell |
| Ctrl+B, Ctrl+U, Ctrl+Z, Ctrl+Y | In Writer and Slides: bold, underlined, take back, do again |
| Ctrl+F | In Writer: find a word |
| Ctrl+D, Ctrl+P | In Slides: another slide, show them (arrows or Space go on, Esc ends) |
| Windows+A | Quick settings and notifications (or click the clock) |
| Windows+L | Lock the screen; your password opens it, if you have one |
| Ctrl+C twice | Ends `desk` if it hangs |

At most six windows are open at a time.

### The older desktop

Type `desktop` in the shell. Everything works with the mouse or the keyboard:

| Key | On the icons | In a window |
|-----|--------------|-------------|
| Arrows | Choose an icon | Move in the window |
| Enter | Open it | Open the chosen file or folder |
| Tab | Next icon | Next window |
| 1-9 | That window on the taskbar | The same |
| 0 | | Back to the icons |
| M, F | | Minimize, fill the screen |
| Delete | | End a task or delete a file (asks first) |
| Esc | Back to the shell | Close the window |

With the mouse, double-click opens an icon, a window moves by its title bar and
resizes by its bottom right corner. The weather comes from wttr.in over plain
HTTP, for the place your network address is in.

## Build it yourself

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
make test-nvme    # the disk on an NVMe controller
make test-iommu   # every device behind an Intel IOMMU
make test-desk    # windows in user space
make test-apps    # the applications in those windows
make test-office  # charts in Sheets, Writer and Slides
make test-usb     # a USB keyboard and mouse, no PS/2
make test-nmi     # a hardware failure while a program runs
make test-users   # accounts: log in, reboot, log in again
make test-users-refused # what a user may not do
make test-ext2    # files and accounts on an ext2 disk
make test-diskerror # a disk that fails a read, a write and a flush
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
| [`kernel/`](kernel/) | Start-up, and in folders: `sched/`, `process/` (system calls), `fs/`, `net/`, `power/` (ACPI), `ui/` (shell, console, desktop) |
| `mm/` | Memory map, page bitmap, physical memory manager, page tables, virtual memory manager, kernel heap |
| `drivers/serial/` | 16550 UART (COM1) driver |
| `drivers/timer/` | 8254 PIT driver |
| `drivers/input/` | i8042 PS/2 controller, keyboard driver, scancode decoder |
| `drivers/pci/` | PCI bus scan through the configuration ports, class names, driver matching, MSI, MSI-X, DMA isolation (VT-d) |
| `drivers/usb/` | xHCI controller, USB keyboards and mice |
| `drivers/net/`, `drivers/storage/`, `drivers/rtc/` | e1000/e1000e and virtio-net, AHCI (SATA) and NVMe, the CMOS clock |
| `drivers/video/` | Framebuffer, bitmap font, text grid and the text console on screen |
| [`lib/`](lib/) | Code with no hardware dependencies, unit-tested on the host, in folders: `fs/`, `net/`, `crypto/`, `font/`, `art/`, `number/`, `text/`, `time/`, `acpi/` |
| [`user/`](user/) | The programs that run in ring 3, in folders: `system/` (`init`, `sh`, `desk`), `apps/` (its applications), `utils/`, `net/`, `games/`, `tests/`, and `lib/`, their system-call library |
| `tests/unit/` | Host-side unit tests |
| `tests/integration/` | QEMU boot and fault-injection tests |
| `tools/` | Development scripts |
| `.github/workflows/` | CI pipeline |
| [`docs/`](docs/) | Design and build documentation, with an index; in folders: `hardware/`, `memory/`, `smp/`, `io/` (files and network), `history/` |

## Known limitations

- Tested only in QEMU (q35 + OVMF). Not tested on real hardware.
- UEFI boot only; legacy BIOS boot is not supported.
- A CPU exception in a program ends that program; any other exception
  except the breakpoint is reported and the kernel panics.
- Hardware interrupts reach the CPU through the I/O APIC (the legacy PICs
  only as a fallback), and the tick comes from the LAPIC timer. The e1000e
  network card and the AHCI disk controller signal with MSI, virtio-net
  and NVMe with MSI-X. Keyboards are PS/2 or USB (not behind a hub), US
  layout.
- The other CPUs start (up to 16, through Limine) and run threads and
  programs, each on its own LAPIC timer tick and run queue, with work
  stealing (tested on 2, 4, 8 and 16 CPUs in QEMU only); the kernel shell
  and desktop stay on CPU 0, which takes every device interrupt. At most 64
  threads. Waiting (for a program, a pipe, a key) sleeps on wait queues
  until woken, without polling.
- The shell, the older desktop and the network services run in the kernel; only
  the programs in `user/`, `desk` among them, run in user mode, with 57 system calls (`spawn` with
  an environment, `wait`, `kill`, pipes, `mmap` with demand paging, TCP
  sockets, standard input and output, open
  files with `dup`, `readdir` and `write_at`; no `fork` or `exec`). A shell
  in user space, `/bin/sh` (pipes, `<` `>` `>>`, `&`, `&&`, wildcards, history, Tab, `$?`, variables), is
  started by typing `/sbin/init` or `sh` at the kernel shell (which is what
  boots; init is not started automatically), with `echo`, `cat`, `ls`, `cp`,
  `mv`, `rm`, `mkdir`, `grep`, `wc`, `ps`, `top` and `fetch` (HTTP) in
  `/bin`; see
  [docs/SYSCALL_ABI.md](docs/SYSCALL_ABI.md).
- User accounts and file permissions, with a limit on the memory and threads
  each user takes, but no groups, no disk quota, and no owners on FAT beyond a
  home directory each.
- Devices are kept to their own memory only with an Intel IOMMU (VT-d), and
  that has been tried only in QEMU.
- The exception (IST) stacks get guard pages only once the kernel's page
  tables are in use; during early boot they are unguarded.
- See [docs/ROADMAP.md](docs/ROADMAP.md) for the open audit findings.

## Documentation

Everything is listed by subject in **[docs/](docs/README.md)**. Good places to
start:

- [Architecture](docs/ARCHITECTURE.md): how the parts fit together
- [Building](docs/BUILDING.md) and [testing](docs/TESTING.md)
- [System calls](docs/SYSCALL_ABI.md), for writing programs
- [Security](docs/SECURITY.md)
- [Roadmap](docs/ROADMAP.md)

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
| 0.11 | Networking, hardening | Networking **done** (e1000, virtio-net, ARP, IPv4, ICMP, UDP, DHCP, DNS, TCP client and server, HTTP); hardening **in progress** (SMEP, SMAP, W^X programs, checked user copies, crash-ordered FAT writes done; see [docs/ROADMAP.md](docs/ROADMAP.md)) |
| 0.12 | SMP | **Experimental**: threads and programs on every CPU (four and eight in QEMU, `make test-smp`, `make test-smp8`); a run queue per CPU with work stealing; device interrupts on CPU 0 |
| 0.13 | Storage and memory | ext2 **done**; `mmap` with demand paging **done**; block layer and NVMe **done** |
| 1.0 | Experimental release | Planned |

## License

Copyright (c) 2026 Angel Angelov. All rights reserved. You may read the code
here, but using, copying, changing or sharing it needs written permission: see
[LICENSE](LICENSE), and open an issue to ask. For running the official
releases that permission is given [above](#try-it-without-building). Versions
published earlier under the MIT License stay under it.

Third-party components fetched at build time keep their own licenses:
Limine (BSD-2-Clause) and limine-protocol (0BSD). They are not part of this
repository. The outlines in `lib/font/fonts.c` come from the fonts Selawik and
Cascadia Mono, which are Microsoft's, under the SIL Open Font License
([OFL.txt](lib/font/OFL.txt)).
