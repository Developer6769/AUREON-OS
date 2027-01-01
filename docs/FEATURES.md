# Features in detail

What the system does from power-on to the desktop. The short version is in the
[README](../README.md).

**Milestones 0.1 to 0.10 are complete, and networking from 0.11; the
rest of hardening is next** (see the
[roadmap](../README.md#roadmap) and [docs/ROADMAP.md](ROADMAP.md)). AUREON OS boots through UEFI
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
  `user/` into the kernel and installed in `/bin`), each in its own
  address space with W^X segments and a 64 KiB stack, talking to the
  kernel through `int 0x80` system calls (`exit`, `write`, `read_key`,
  `poll_key`, `sleep`, `time`, `getpid`, `yield`, `read_file`,
  `write_file`, `append_file`, `list`, `clear`, `move_cursor`,
  `screen_size`, `spawn`, `wait`, and the file descriptor calls `open`,
  `close`, `read`, `write_fd`, `seek`, plus `chdir`, `getcwd` and `stat`;
  42 in all, see [SYSCALL_ABI.md](SYSCALL_ABI.md)) whose pointers are checked; a fault
  in a program ends only that program, and Ctrl+C or `kill` stops one (on its way back to user
  mode, never in the middle of a system call). Type a program's name or path to run
  it, with `&` to run it in the background: the games `starfall` (steer
  your ship, catch the stars, dodge the rocks; the best score is kept) and
  `worm` (steer a growing worm to the food), `life` (Conway's Game of Life,
  animated), `tree` (a directory and everything under it),
  `note` (keeps notes in `notes.txt` in the home directory), `hello`, `spin`, `churn`
  (writes and reads a file until stopped), `fault`;
- finds the network card (Intel e1000/e1000e or virtio-net), gets an address by DHCP, and
  speaks ARP, IPv4, ICMP, UDP, DNS and TCP: `ping` a host by name or
  address, look names up with `host`, download files over HTTP with
  `wget` (into memory or onto the disk), serve files with `httpd`, and
  send and receive raw UDP and TCP with `udp` and `nc`;
- draws a graphical desktop (`desktop`) with pixel-art icons and windows
  that overlap, move, resize, minimize and maximize: Files (browse, open,
  delete), System, Network, Monitor (two minutes of processor, memory and
  network graphs), Tasks (each thread's CPU use, and ending one), Calculator (whole numbers), Calendar
  and Themes (five, kept in `theme.txt` in the home directory); a clock
  widget and a weather widget (from wttr.in over plain HTTP, for the place
  the network address is in: on opening, every 30 minutes, and on W or a
  click), and
  a mouse pointer (PS/2 mouse on IRQ 12);
- has windows in user space too: `desk` is a program that takes the screen
  and shows up to six windows, each with a program: terminals with a shell
  (Ctrl+T) and the applications Files (go through folders, open, make, delete),
  Notepad (asks before changes are lost), Sheets (a spreadsheet of 26 columns
  and 1000 rows: `+ - * / ^ %`, comparisons, SUM, AVERAGE, MIN, MAX, COUNT, ROUND,
  ABS, SQRT and IF; formulas move along when copied; charts as cells, `=CHART(A1:B5)`, `LINECHART` and
  `PIECHART`; CSV files), Writer (headings,
  lists, bold, italic and underlined text; take back and do again; find; Markdown files,
  and one with code, tables or quotes, which it would lose, is not opened), Slides (a
  talk as `.slides.md`, each title a slide; shown in its window), Calculator (decimals of 15 digits),
  Task Manager (load of each program, graphs, End task) and Settings (five color
  themes, light or dark windows, both kept; network, time, about the system).
  It looks like the kernel's desktop: icons, the aurora, the time and the
  weather (from wttr.in) in panels, a calendar, a monitor, and a
  bar with the open programs, the network, the battery and the clock, and Start, which finds
  programs by name and turns the machine off. Windows are moved, resized by any edge, minimized,
  maximized, and put on a half or a quarter of the screen by dropping them at
  its edge or with the logo key and an arrow; Alt+Tab chooses one, Alt+F4 closes
  it, the logo key with D shows the desktop. A program started from it can have a
  window to draw in: `paint`, from Files, a terminal, or with `desk /bin/paint`.
  Text is copied, cut and pasted between applications and terminals, and files
  in Files; the right button opens menus; quick settings (logo key with A) list
  the latest notifications; the logo key with L locks the screen until the user's
  password is typed;
- sets up the PS/2 keyboard on IRQ 1 and the framebuffer, and once boot is
  done starts a shell of 85 commands (`help`, `echo`, `version`, `uptime`,
  `mem`, `stats`, `pci`, `cpu`, `date`, `history`, `clear`, `about`,
  `reboot`, `shutdown`, and the file commands `ls`, `cd`, `pwd`, `mkdir`,
  `touch`, `cat`, `write`, `append`, `cp`, `mv`, `rm` over one tree: a
  filesystem in memory with the SATA disk's FAT12, FAT16 or FAT32 volume
  (long file names, readable by mtools and other systems) mounted at
  `/disk`, or, on a disk without FAT, its ext2 volume, with its owners
  and permission bits (ext2 revision 0/1, 1-4 KiB blocks; no extents, so
  not ext3/ext4 with a journal or extents; read-only after a change was cut
  short, until `e2fsck` on another system); `disk`, `mount`, `umount`, `mounts`, `format disk`, `df` and
  `checkfs` (finds lost clusters, broken and cross-linked chains; `-f`
  frees lost clusters) for the disk; `install`, which copies the running
  system onto the disk so it boots by itself, without the ISO; the text tools `head`,
  `tail`, `wc`, `grep`, `sort`, `uniq`, `nl`, `rev`, `tee`, `seq`, `find`,
  `hexdump`, `crc32`, `sha256` and `base64`; `/proc`, live read-only files
  about the system (`version`, `uptime`, `meminfo`, `cpuinfo`, `threads`,
  `net`, `arp`, `tcp`, `battery`) and `/dev` (`null`, `zero`, `random`, `console`);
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
[idt] loaded: 32 exception gates, 23 IRQ gates, limit=0x0fff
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
also boots it 23 more
times with `selftest=<case>` on the command line, which makes the kernel
deliberately trigger a divide error, invalid opcode, general protection
fault, page fault, double fault, a double free of a physical page, a write
to its own code, a jump into its data, an overflow of the kernel stack or
the double fault stack, a write into an allocation's guard page, a bad free
of kernel memory, a heap double free, bad free or overflow, an interrupt
with no handler, a fault inside the screen drawing code, or an unlock of a
mutex the thread does not hold, a spinlock taken twice or never let go, a
smashed stack, a call from the kernel into a user page
(refused by SMEP), or a read of a user page outside the checked copies
(refused by SMAP), and checks each
report and panic on serial and on screen (see
[docs/TESTING.md](TESTING.md)).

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
