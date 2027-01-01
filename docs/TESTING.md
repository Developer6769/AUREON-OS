# Testing

This document describes the tests that exist today and how to run them.
Test categories that do not exist yet are listed as planned.

## Summary

| Check | Command | Runs in CI | Status |
|-------|---------|------------|--------|
| Formatting | `make check-format` | Yes | Implemented |
| Build (warnings are errors) | `make` | Yes | Implemented |
| QEMU boot test, in four parts at the same time | `make test`; one of them: `make test-part-shell`, `-disk`, `-programs`, `-desktop` | Yes | Implemented |
| QEMU shutdown and reboot tests | `make test-power` | Yes | Implemented |
| QEMU fault-injection tests | `make test-faults` | Yes | Implemented |
| QEMU boot test on a virtio-net card | `make test-virtio` | Yes | Implemented |
| QEMU boot on an NVMe disk: format, install, mount again, run a program from it, `checkfs` | `make test-nvme` | Yes | Implemented |
| QEMU boot with every device behind an Intel IOMMU, on a SATA and on an NVMe disk: a stray device write blocked and reported, install, `checkfs`, `ping` | `make test-iommu` | Yes | Implemented |
| QEMU boot with a USB keyboard and mouse and no PS/2 controller: typing, a held key, Ctrl+C, the desktop, unplugging and plugging in | `make test-usb` | Yes | Implemented |
| QEMU boot with an NMI while a program computes in ring 3: the kernel reports it and stops | `make test-nmi` | Yes | Implemented |
| Rights a program is without (`sandbox`): reading works; removing, copying, spawning and connecting are refused; a nested sandbox cannot give a right back; `-w` leaves the one | `make test` | Yes | Implemented |
| Windows in user space (`desk`): shells in two terminals, the settings, changing and closing windows, as `desk` says which is in front, and the colors of its title bar; Start, a program found by its name, a window chosen on the bar and the power button, with the mouse; windows on halves, quarters and all of the screen, restored, resized by an edge, minimized from the bar, Alt+Tab, Alt+F4, all of it read from pixels; turning off refused to a program without the screen (`fault power`); the console back after leaving, and after a program with the screen was ended, or the shell that ran it; refused in a sandbox and in the background | `make test-desk` | Yes | Implemented |
| `format disk` leaves a disk alone that is not empty (FAT, ext2) unless told `erase` | `make test-install`, `make test-ext2` | Yes | Implemented |
| The Windows download: unpacked and started with its launcher, up to the shell | CI job `windows` | Yes | Implemented |
| Two programs draw in windows of `desk`: keys and the mouse reach the one in front, closing it leaves the other, read from the screen's pixels (`paint`); the same from a terminal; a program that writes nonsense to its window, floods it and hangs stops nothing else (`fault window`) | `make test-desk` | Yes | Implemented |
| The applications of `desk`: a program run and a file deleted from Files, a file changed in Notepad and saved, and closed without saving; Settings' light and dark windows and a color theme, by mouse, read from pixels, and kept; an icon opened with the keys and one with a double click; the calendar from the panel with the time, and the monitor; Task Manager ends a program of the desktop and not the kernel's shell; the calculator's keys (`calculator 1.5*3=`); a file copied in Files, text chosen, cut and pasted in Notepad and into a terminal, the menu of the right button; a sheet with a formula filled down, saved as CSV | `make test-apps` | Yes | Implemented |
| Charts in Sheets: one made with the button and read from pixels, taken back, chosen with a click, copied and saved; Writer and Slides: a title, a list, bold and italic text by buttons and keys, taken back and done again, and the Markdown that is saved; slides added, moved, shown and deleted; both files opened from Files | `make test-office` | Yes | Implemented |
| The locked screen: any key opens it for a user without a password (`make test-desk`); a wrong password and Ctrl+C do not, the right one does | `make test-users` | Yes | Implemented |
| `/bin/sh`: a line edited, brought back and completed, `&&` and `\|\|`, wildcards, a script with words (`make test`); Ctrl+C in a terminal ends the program, also in a second shell, and not the shell | `make test-desk` | Yes | Implemented |
| A program that has the screen and hangs is ended by the second Ctrl+C (`fault hang`) | `make test-desk` | Yes | Implemented |
| Shared memory: seen by both programs, by no other, kept for the last one, freed after an end, a fault and a start that failed (`memtest shared`) | `make test-desk` | Yes | Implemented (without the page mark a failed start panics the kernel) |
| User accounts: passwords, login, homes, permissions, pipes; a user's threads, aliases and script end with the session; the accounts and the login after a reboot | `make test-users` | Yes | Implemented |
| An ext2 disk from `mke2fs`: files, programs and accounts on it, permissions; `e2fsck` checks the result; the same disk marked as not clean is read-only, with its accounts in force | `make test-ext2` | Yes | Implemented |
| What a user may not do, by commands and by programs, on the disk under another spelling | `make test-users-refused` | Yes | Implemented |
| The accounts file: written and read back, cut short, ids that would make a user root, 100,000 random damages | `make unit-test` | Yes | Implemented |
| QEMU boot on a disk that fails one read, one write and one flush: the AHCI port is restarted, each command tried again, the file intact | `make test-diskerror` | Yes | Implemented |
| QEMU install test: install on a blank disk, then boot that disk alone | `make test-install` | Yes | Implemented |
| QEMU boot on the fallbacks (`ioapic=off lapictimer=off`): type, `sleep 1`, `uptime`, power off | `make test-fallback` | Yes | Implemented |
| QEMU boot on four CPUs: the APs start, all four allocate heap memory and pages at once (12000 locked increments counted), a remapped page is seen by the three APs after a TLB shootdown; threads on every CPU (`sched_smp_self_test`: one pinned per CPU and three free ones allocating, yielding, sleeping and starting children at once); a pipeline in `/bin/sh`; four busy programs at once, then `memtest` alone; `/proc/cpuinfo` must show system calls from programs on every CPU; power off | `make test-smp` | Yes | Implemented (removing the shootdown makes it fail) |
| The same session on two and on eight CPUs (one busy program per CPU; system calls from programs on every CPU) | `make test-smp2`, `make test-smp8` | Yes | Implemented |
| The same session on sixteen CPUs, the most the kernel takes; eight busy programs, which is what fits on one shell line | `make test-smp16` | No (slow under TCG) | Implemented |
| User-space TLB shootdown (in the SMP session): a user page of a space loaded on CPU 1 is unmapped, freed and replaced from CPU 0, and CPU 1 must read the new page; the space is freed once its thread ended on CPU 1, with every page back | `make test-smp`, `test-smp2`, `test-smp8` | Yes | Implemented (removing the shootdown in `vmm_space_unmap_free` makes it fail) |
| Randomized SMP stress, seeded (in every SMP boot, seed 1, 150 rounds): five threads map and unmap kernel pages (shootdowns from every CPU at once), allocate heap blocks, make user address spaces run by a child (pinned to a random CPU half the time, checked) and destroyed, wake sleepers while they are asked to end, and increment under one contended lock; nothing may be lost. Nine programs made and ended at once | `make test-smp`, `test-smp2`, `test-smp8`; longer: `make test-smp-long SEED=n ROUNDS=n` (2, 4 and 8 CPUs) | Yes (not the long one) | Implemented |
| Deadlock detection: a spinlock wait longer than 30e9 TSC cycles panics, naming the lock, its holder and the waiter (booted on two CPUs, CPU 1 waits for a lock CPU 0 keeps) | `make test-faults` (`lock-deadlock`); unit test `test_spinlock` with a fake clock | Yes | Implemented |
| Open-file descriptions: `dup` and a child's standard input share one offset with the original; closing one leaves the other open (`filetest`) | `make test` | Yes | Implemented (`dup` copying the description fails it) |
| Open files stay the file that was opened: removed while open and its name given to another, the old one is still read and written in memory, and "not found" on the disk, and the new one is never touched (`filetest`, `filetest disk`; `test_ramfs` for the RAM filesystem) | `make test` (FAT), `make test-ext2`, `make unit-test` | Yes | Implemented (the kernel before this change fails it) |
| FPU and SSE: two programs keep different XMM0-15, MXCSR and x87 control words across 2000 switches (`fputest`) | `make test` | Yes | Implemented (removing FXSAVE/FXRSTOR fails it) |
| Block devices: registration rules (name, sector size, functions, a full table), lookup, and range checks before the driver (past the end, empty, over 65535 sectors, wrapping 2^64), with a RAM disk | `make unit-test` | Yes | Implemented |
| A thread asked to end while awake, then sleeping about 3 hours, ends within 1 s (the request is not lost before the sleep; a user program's `SYS_SLEEP`) | `make test` (boot self-test) | Yes | Implemented (disabling the check panics the boot) |
| RAM files built by appends: 10000 one-byte appends take at most 16 allocations, every byte in order; a replace shrinks to its size; the 1 MiB limit holds | `make unit-test` | Yes | Implemented |
| Memory primitives: `memcpy` and `memset` at every length to 70 and 8 alignments with guard bytes, `memmove` overlapping both ways, unsigned `memcmp` and `strcmp` | `make unit-test` (`test_string`) | Yes | Implemented |
| RAM file writes at an offset: over the middle, past the end over zeros, 512 blocks written at the end in at most 12 allocations, the 1 MiB limit, a directory refused | `make unit-test` (`test_ramfs`) | Yes | Implemented |
| FAT reads past the cache: a contiguous 64000-byte file in under 10 requests; every offset and length class on scattered files; a sector changed in the cache is written before a read past it | `make unit-test` (`test_fat`) | Yes | Implemented |
| FAT repair: `checkfs -f` on a disk with an unreadable or broken directory frees nothing that is in use; an append to a file whose chain is longer than its size; a directory whose chain loops ends; 4100 volumes with random bytes changed: every operation ends, inside the disk and its memory | `make unit-test` (`test_fat`) | Yes | Implemented (the first three fail without their fix) |
| Program files made to do harm: code in the last page of user space, 40 MiB of zeros; refused, and the shell goes on (`fault images`) | `make test`; bounds in `make unit-test` (`test_elf`) | Yes | Implemented |
| All physical memory given to programs: each gets an error, the kernel goes on (`memtest exhaust`) | `make test` | Yes | Implemented; the case of no page left for a page table is not forced |
| A user's quota of files in memory counts the gap a write past the end fills (`memtest share`) | `make test-users` | Yes | Implemented |
| `httpd` run by root refuses (403) a file only root may read | `make test` | Yes | Implemented |
| More holes in the kernel's address space than it can list: 700 files of one heap chunk each, every other one removed, then the rest (`memtest holes`) | `make test` | Yes | Implemented (panics without the fix) |
| FAT writes at an offset: 900 random ones against a model on FAT12, 16 and 32, gaps, a full disk, a power loss at every write; in the OS, `fault on-disk` | `make unit-test` (`test_fat`), `make test` | Yes | Implemented |
| A user's half of the disk: a second file of 16 MiB on 62 MiB is refused, and one fits once the first is gone (`memtest disk`); a tree's clusters against `fat_check()`, a looped directory | `make test-users`, `make unit-test` (`test_fat`) | Yes | Implemented |
| The same on ext2, by owner: 64 MiB written until refused, and again once removed (`memtest fill`); a name of 200 letters listed | `make test-ext2`, `make unit-test` (`test_ext2`) | Yes | Implemented |
| A file named like a command line, opened in the desktop, runs nothing (`fault quote`) | `make test` | Yes | Implemented (the old code ran it) |
| An AML reference to no object is refused | `make unit-test` (`test_aml`) | Yes | Implemented (reads address 0 without the fix) |
| Wait list (the ids behind a wait queue): order, removal, a full list, take one or all, 200000 random steps against a model | `make unit-test` | Yes | Implemented |
| Wait queues on several CPUs, seeded by `smpstress=SEED`: 4000 ping-pong hand-offs with random spins before and after each check, listing and sleep (`wait_wake_all` and `wait_wake_one`); 3 producers and 3 consumers on different CPUs sharing one queue; a waiter killed while asleep ends and leaves the queue. Every wait is without limit, so a lost wake-up stalls it and the test panics | every boot (`make test`, `test-smp*`) | Yes | Implemented (a `sched_wake()` that forgets a wake-up for a thread not yet asleep stalls the boot: "sched SMP self-test: a thread did not end within 30 s") |
| Pipes on several CPUs: readers asleep on an empty pipe see the end when the last writer closes; writers asleep on a full one fail when the last reader closes; 3 writers and 3 readers move 9000 bytes, each read once | every boot | Yes | Implemented |
| System calls with random arguments: 32,000 calls from 8 programs, none of which may stop the kernel or make it write outside the memory it was given (`fuzz SEED`; without a seed, new calls each time) | `make test` | Yes | Implemented (seed 1) |
| Wait latency: a pipe round trip and starting and waiting for a program, timed (`waitbench`) | `make test` | Yes | Implemented (prints the averages) |
| Host-side unit tests (with AddressSanitizer and UBSan) | `make unit-test` | Yes | Implemented |
| FAT interoperability with mtools, both ways | `make test-fat` | Yes | Implemented |
| Regression tests | part of the above | Yes | Implemented: fixed bugs get a check where the fault can be produced (see [ROADMAP.md](ROADMAP.md); F7 has none): fault cases such as `stack-smash`, shell steps such as `fault pointers`, `fault files` and `fault dir &`, unit tests such as `test_fat` and `test_madt`. `test_ext2` reads and changes images `mke2fs` makes (e2fsprogs), with `e2fsck` as the judge, cuts changes short after every write and fuzzes 7000 damaged copies |

## Formatting

`make check-format` runs `clang-format --dry-run --Werror` over every kernel
source and header, using the style in `.clang-format`. `make format`
applies the style in place.

## Host-side unit tests

`make unit-test` builds and runs every `tests/unit/test_*.c` as a separate
program on the build machine (not in QEMU). This works for kernel code
that is pure computation, with no hardware access.

- Each test is linked with the kernel sources it tests, listed in the
  `Makefile` as `UNIT_TEST_LINK_<test name>`.
- They are compiled with the host compiler, the same warnings as the kernel
  (`-Werror`), and **AddressSanitizer + UndefinedBehaviorSanitizer**, so
  out-of-bounds accesses and undefined behaviour in the code under test
  abort the run.
- `tests/unit/unit_test.h` is a deliberately minimal framework: `CHECK_EQ`
  records each failure (printing the expression, expected and actual values)
  and keeps going; the exit status is non-zero if anything failed.

| Test | Code under test | Checks |
|------|-----------------|--------|
| `test_gdt_descriptor` | `arch/x86_64/gdt_descriptor.h` | Flat 64-bit kernel/user descriptors against their known encodings; base/limit field splitting; truncation of oversized fields; 16-byte TSS descriptors and the available/busy types |
| `test_format` | `lib/format.c` | Hex formatting, zero padding, exact-fit and too-small buffers, NULL/zero-size output |
| `test_idt_descriptor` | `arch/x86_64/idt_descriptor.h` | Kernel interrupt gate with an IST stack and user trap gate against their known encodings; each offset byte in its own field; truncation of oversized IST, type and DPL fields |
| `test_page_bitmap` | `mm/page_bitmap.c` | Starts all used; lowest-first allocation until exhausted; free and reuse below the search hint; double free and out-of-range pages rejected; padding bits in a partial last word never allocated; ranges clipped without overflow and counted exactly; zero pages |
| `test_paging` | `arch/x86_64/paging.h` | Table indexes per level (kernel and HHDM base addresses, one distinct index per level); entry encoding and decoding, with offset bits and bits above 51 masked; canonical address boundaries |
| `test_tcp` | `kernel/net/tcp.c`, with the network below it replaced | 300,000 random calls and segments from a peer that knows the sequence numbers: the connection table stays consistent, received bytes are the ones sent, no buffer overrun (AddressSanitizer), no leak; data on a stray SYN is not taken |
| `test_page_table` | `mm/page_table.c` | Map and translate; tables shared between neighbouring pages; rejected arguments allocate nothing; unmap; running out of table memory halfway; user bit propagated to shared tables; translation through 2 MiB and 1 GiB pages (ignoring the PAT bit) and refusal to map inside them. Runs on simulated physical memory at 0x40000000, so a physical/virtual mix-up aborts under ASan |
| `test_heap` | `mm/heap.c` | Alignment and block placement; merging in all 6 orders of freeing three neighbours; bad pointers, corrupted headers and double frees (also of a block merged into the one before it) changing nothing; growth, chunk release and a failing grow; overflowing sizes; a 20000-step random run with fill patterns verified before every free. `heap_check()` runs after every operation |
| `test_va_range` | `mm/va_range.c` | Rejected areas; first-fit allocation to exhaustion; frees merging with the range before, after and both; reuse of freed space; double frees, overlaps and out-of-area frees changing nothing; a full free list refusing a new hole but allowing merges; a long mixed sequence. The free list's invariants are checked after every operation |
| `test_pit_divisor` | `drivers/timer/pit_divisor.h` | Divisors for 100 Hz, 1 kHz and the fastest rates; refusal of 0 Hz, of rates too slow for 16 bits and faster than the input clock; round-to-nearest for every rate from 19 Hz to 20 kHz; tick lengths in nanoseconds; 65536 written as 0 |
| `test_aurora` | `lib/art/aurora.c`, `lib/art/pixel_art.c` | The wallpaper is the same picture at any zoom, in every theme; every icon is 16 by 16 known letters |
| `test_decimal` | `lib/number/decimal.c` | Reading and writing numbers; rounding half away from zero; sums that cancel or differ greatly in size; products, quotients and roots to 15 digits; overflow, underflow and division by zero |
| `test_scancode` | `drivers/input/scancode.c` | Make and break codes; every printable key with and without Shift; both Shifts; Caps Lock for letters only, inverted by Shift, toggled once while held; Ctrl+letter control characters and Alt; `0xe0` keys and their releases; Print Screen's fake Shift; the Pause sequence; controller replies ignored; every byte in every state under the sanitizers; the byte queued for each key (`scancode_typed_byte()`): the editing key codes, nothing for releases and keypad twins, no character byte at 0x80 or above |
| `test_font` | `drivers/video/font.c` | Every glyph row 5 characters of `#` and `.`; only the space blank; no two glyphs alike; bit order; the box drawn for characters outside printable ASCII; rows out of range |
| `test_text_grid` | `drivers/video/text_grid.c` | Newlines and carriage returns; deferred wrap (a full-width line then a newline leaves no blank line); scrolling, also from a wrap on the last row; Backspace, also across a wrapped line; tabs, also at the edge; clearing; attributes kept by each cell, moved when scrolling, default in blank cells; 20000 random characters with the attribute changing now and then; scrollback: rows kept in a ring of limited size, the view moved back and forward and clamped at both ends, attributes kept, writing returning to the bottom, a clear emptying it, and 20000 random writes and view moves. A screen built only from the draw and redraw requests must match the view, attributes included, after every change |
| `test_chart` | `lib/office/chart.c` | What of a range is names and what numbers; round scales around numbers of any size |
| `test_rich` | `lib/office/rich.c` | Markdown read and written, and what is refused; typing, kinds, looks, Enter; 20000 random texts that come back from their files, each change taken back and done again; random files; its limits |
| `test_sheet` | `lib/office/sheet.c` | Every operator, function and error of a formula; a chain of 1000 cells and a ring; formulas copied on; CSV read and written, its limits, and random bytes |
| `test_line_editor` | `lib/text/line_editor.c` | Typing, Backspace and Delete; Left, Right, Home, End, Ctrl+A and Ctrl+E; Enter and Ctrl+C with the cursor mid-line; the 120-character limit; history order, the 16-entry limit, skipped empty and repeated lines, the kept draft, editing a recalled line; Tab completion with one match, several, a word that starts another, no match, the cursor mid-word, and the line full; 200000 random keys, Tab included. The output goes to a simulated terminal, which must show exactly the line, cursor included, after every key |
| `test_line_style` | `lib/text/line_style.c` | Which characters are a message's tag: a `[` at the start of a line through the next `]`, an unclosed tag ending with its line, backspaces and carriage returns leaving the state alone |
| `test_rtc` | `drivers/rtc/rtc_decode.c` | CMOS clock registers in BCD and binary, 24- and 12-hour (12 AM, 12 PM), leap days; impossible values rejected; every time of day in BCD decoded back |
| `test_cpuid` | `arch/x86_64/cpuid_decode.c` | Vendor and brand strings (leading and trailing spaces, no terminator), family/model/stepping with the extended fields counted only where they apply, feature names, truncation to whole names |
| `test_pci` | `drivers/pci/pci_config.h`, `pci_class.c` | Configuration addresses for each field, their limits and the dropped low offset bits, every bus/device/function combination decoded back; class names for q35's devices, the fallbacks, a name for every class and subclass; descriptions, truncation into a small buffer, and the longest fitting `PCI_DESCRIPTION_SIZE` |
| `test_args` | `lib/text/args.c` | Blank lines; spaces and tabs; quotes at the start, middle and end of arguments, adjacent, empty and holding a tab; unterminated quotes and too many arguments leaving no arguments; zero room. Each input is an exact-size heap copy, so reading past its end aborts |
| `test_ring_buffer` | `lib/ring_buffer.h` | Empty queue; first-in first-out order; a full queue dropping and counting new bytes, keeping the old ones; counters wrapping past 2^32; interleaved puts and gets |
| `test_cmdline` | `kernel/cmdline.c` | `key=value` lookup; bare flags and empty values; no prefix, suffix or value matches; extra spaces and duplicate keys (first wins); invalid arguments; exact value comparison; no read past `CMDLINE_MAX_LENGTH` in unterminated input |

The framework was validated by introducing a wrong expectation and
confirming that the run reported it and exited with status 1.

## Build

The kernel is compiled with `-Wall -Wextra -Werror` and additional warnings
(see `WARNINGS` in the `Makefile`), so any compiler warning in
project-owned code fails the build. Third-party headers are included with
`-isystem` so their warnings are not reported.

## QEMU boot test

`tests/integration/boot_test.py`, run by `make test`.

The session typed into the shell is in four parts, `PARTS`, which `make test`
runs at the same time, each on a machine and an empty disk of its own. Typing
takes 3 to 4 minutes a part; one after another they took 14. A part may use
only what it made itself. Each new step goes where what it needs is, and a part
that types for more than 5 minutes is due to be split.

The test boots `build/aureon-os.iso` in QEMU (q35 machine, 256 MiB, OVMF
UEFI firmware) with no display and COM1 connected to a pipe, then checks:

1. **Expected output, in order, within 10 minutes:**
   ```
   AUREON OS <version>
   [boot] Limine base revision 6 accepted
   [boot] command line: ""
   [gdt] loaded: cs=0x08 ds=0x10 es=0x10 fs=0x10 gs=0x10 ss=0x10
   [tss] loaded: tr=0x28 type=busy
   [idt] loaded: 32 exception gates, 23 IRQ gates, limit=0x0fff
   [pic] IRQ 0-15 remapped to vectors 0x20-0x2f, all masked
   [idt] self-test: int3 handled, execution resumed, registers preserved
   [boot] HHDM offset 0x<16 hex digits>
   [memmap] <n> regions, usable <n> KiB
   [pmm] tracking <n> pages, bitmap <n> KiB at 0x<not 0>, free <n> KiB
   [pmm] self-test: 2 pages allocated, written, verified and freed
   [vmm] switched to kernel page tables, cr3=0x<16 hex digits>
   [vmm] kernel image <n> KiB mapped W^X, HHDM <n> pages, <n> page tables, NX on
   [vmm] self-test: CR3 in use, sections W^X, page mapped, written, read back and unmapped
   [vmm] allocator self-test: 3 pages at 0xffffd00000001000 zeroed, guarded, written, freed and reused
   [tss] IST stacks moved to guarded mappings: 0xffffe00000025000 0xffffe00000045000 0xffffe00000065000
   [heap] self-test: blocks of 24 to 100000 bytes written, checked and freed, large chunk returned, 64 KiB kept
   [fb] <w>x<h>, 32 bpp: text console of <n>x<n> cells, 12x18 pixels each
   [vmm] running on the kernel stack 0xffffe00000001000-0xffffe00000011000, guard page below
   [pmm] reclaimed <n> KiB of bootloader memory from <n> regions, free <n> KiB
   [lapic] registers at 0x00000000fee00000 mapped at 0xffffd8<10 hex digits>, virtual wire mode: LINT0 ExtINT, LINT1 NMI
   [pit] channel 0 at 100 Hz: divisor 11932, tick 10000151 ns, IRQ 0 unmasked
   [pit] self-test: 10 ticks received with interrupts enabled
   [kbd] PS/2 keyboard on IRQ 1: scanning enabled, scancode set 1, US layout
   [pci] 6 functions found
   [pci]   00:00.0 8086:29c0 host bridge             (and the other five q35 functions)
   [boot] early initialization complete
   [shell] AUREON OS shell; type 'help' for commands
   aureon> help
   ...                                   (a typed shell session, below)
   ```
   The name and version are read from `kernel/version.h`, so the test never
   falls out of sync with the kernel. Each expected line is a regular
   expression that must match the whole line; most are literal text. Sizes
   that depend on the firmware's memory map are matched by pattern; the
   individual memory map lines in between are not checked.

   The shell session is typed: before waiting for each step's output, the
   test connects to the QEMU monitor (on a Unix socket in the run's
   temporary directory) and sends the step's keys with `sendkey`, 150 ms
   apart. It covers every command, quoting, a Backspace correction, an
   unknown command, too many arguments, an unterminated quote, Ctrl+C, an
   empty line, history with Up, editing in the middle of a line, Tab
   completion and the `pci` command, and prints enough to scroll the screen; [SHELL.md](SHELL.md) lists the
   steps. Lines are matched as a terminal shows them: a backspace moves the
   cursor left and characters overwrite.
2. **No unexpected fatal errors:** any line containing `FATAL` or `PANIC`
   that is not itself the next expected line fails the test immediately.
3. **The kernel keeps running:** after the last line, the VM must still be
   running 2 seconds later. QEMU runs with `-no-reboot`, so a CPU reset,
   such as a triple fault, makes QEMU exit and the test fail.
4. **The screen shows the same text** (every case): the test takes a
   `screendump` through the monitor and reads the text off it by matching
   every 12x18 cell exactly against the glyphs parsed from
   `drivers/video/font.c` (`tests/integration/screen_text.py`). It must
   equal the end of the serial output from the `[fb]` line on, as the
   console wraps and scrolls it, with the cursor bar right after the last
   prompt (or at the start of the line after a panic). `[exception]` and
   `[panic]` lines must be red and all other text light gray. See
   [FRAMEBUFFER.md](hardware/FRAMEBUFFER.md).

Each run boots with a private, temporary copy of the OVMF variable store,
deleted afterwards. The firmware writes to the store on every boot, and a
shared copy was once left corrupt by an interrupted run, which made every
later boot hang in the firmware.

The captured serial output is printed and saved to
`build/boot_test_<case>.log` (`build/boot_test_disk.log`, for one part). In CI, it is uploaded as part of the
`aureon-os-boot` artifact, together with the ISO and kernel ELF.

Exit status: `0` pass, `1` test failure, `2` setup error (for example, a
missing ISO or firmware file).

### How the test itself was validated

Before it ever ran against the real kernel, the harness was run against a
fake QEMU that prints scripted output. That confirmed that a normal boot
passes and that each failure mode is reported distinctly: a `FATAL` line,
an early VM exit after the last line, a hang (timeout), and a missing
input file.

## QEMU fault-injection tests

`make test-faults` checks that CPU exceptions are reported correctly, and
that the kernel's own consistency checks fire, which can only be tested by
causing the failure. It builds one extra image per case under
`build/selftest/`, identical to the normal image except that the boot entry
has `cmdline: selftest=<case>`. With that option the kernel deliberately
triggers the failure after early initialization (see `kernel/selftest.h`).
Each image is booted with `boot_test.py --case <case>`.

| Case | Failure triggered | Expected report |
|------|-------------------|-----------------|
| `fault-de` | `div` by zero | `#DE Divide Error (vector 0x00)`, error 0 |
| `fault-ud` | `ud2` | `#UD Invalid Opcode (vector 0x06)`, error 0 |
| `fault-gp` | read of a non-canonical address | `#GP General Protection Fault (vector 0x0d)`, error 0 |
| `fault-pf` | read of an unmapped address | `#PF Page Fault (vector 0x0e)`, error 0, `cr2=0x0000700000000000` |
| `fault-df` | `int3` with RSP pointing at unmapped memory | `#DF Double Fault (vector 0x08)`, error 0, interrupted `rsp=0x0000700000000000` |
| `vmm-write-text` | write to the first byte of `.text` | `#PF Page Fault (vector 0x0e)`, error `0x3` (present, write), `cr2=0xffffffff80001000` |
| `vmm-exec-data` | call the first byte of `.data` | `#PF Page Fault (vector 0x0e)`, error `0x11` (present, instruction fetch) |
| `kernel-stack-overflow` | push until RSP reaches the kernel stack's guard page | `#DF Double Fault (vector 0x08)` on IST1, interrupted `rsp=0xffffe00000001000` |
| `ist-stack-overflow` | on the IST1 stack, push until RSP reaches its guard page | `#DF Double Fault (vector 0x08)` on a fresh IST1 stack, interrupted `rsp=0xffffe00000021000` |
| `vmm-alloc-guard` | write 8 bytes below a 1-page `vmm_alloc_pages()` allocation | `#PF Page Fault (vector 0x0e)`, error `0x2` (not present, write), `cr2=0xffffd00000011ff8` (the allocation is at `0xffffd00000012000`, after the heap's chunk) |
| `vmm-bad-free` | free a 2-page allocation as 1 page | No exception; `[panic] KERNEL PANIC: vmm_free_pages: not an allocation from vmm_alloc_pages` |
| `heap-double-free` | `kfree` the same block twice | No exception; `[panic] KERNEL PANIC: kfree: double free` |
| `heap-bad-free` | `kfree` a stack address | No exception; `[panic] KERNEL PANIC: kfree: not a heap pointer` |
| `heap-overflow` | write 40 bytes into a 32-byte block, then `kfree` the block after it | No exception; `[panic] KERNEL PANIC: kfree: corrupted block header (heap overflow?)` |
| `pmm-double-free` | the same physical page freed twice | No exception; `[panic] KERNEL PANIC: pmm_free_page: page is not in use (double free or untracked page)` |
| `mutex-not-owner` | unlock a mutex that no thread holds | No exception; `[sched] mutex selftest in thread shell`, then `[panic] KERNEL PANIC: mutex_unlock: not held by this thread` |
| `lock-twice` | take a spinlock this CPU already holds | No exception; `[panic] KERNEL PANIC: selftest: lock taken twice on one CPU` (locks record their holder's CPU) |
| `smep` | map a user page holding `ret` and call it from the kernel | `#PF Page Fault (vector 0x0e)`, error `0x11` (an instruction fetch from a present page), `cr2=0x400000`: SMEP is on |
| `smap` | map a user page and read it from the kernel, outside `copy_from_user` | `#PF Page Fault (vector 0x0e)`, error `0x1` (a read of a present page), `cr2=0x400000`: SMAP is on |
| `stack-smash` | write 32 bytes into a 16-byte local array, then return | `KERNEL PANIC: stack smashing detected (stack protector canary overwritten)`: the kernel's stack protector caught the overwritten canary |
| `irq-unhandled` | `int $0x23`, the vector of IRQ 3, which has no handler | No exception; `[irq] unexpected IRQ 0x03 (vector 0x23) at rip=...`, then `[panic] KERNEL PANIC: unhandled IRQ` |
| `fb-fault` | point the framebuffer at an unmapped address, then print | `#PF Page Fault (vector 0x0e)`, error `0x2`, raised while drawing; the report faults again while drawing, and the report of that fault goes to serial only (see [FRAMEBUFFER.md](hardware/FRAMEBUFFER.md)). The screen must show the log up to `[selftest] triggering fb-fault` and nothing after |

For every case the test expects the normal boot lines up to the PCI
list, the command line echo `selftest=<case>`, the line
`[selftest] triggering <case>`, then the case's report and panic line
(`[panic] KERNEL PANIC: unhandled CPU exception` for the CPU faults),
`[panic] system halted`, and finally that the VM stays halted and the
screen shows the same report. The double fault case is reported only
because its IDT gate switches to the dedicated IST1 stack; without it the
CPU would triple fault and QEMU would exit, failing the test. Each case
disables interrupts before it triggers its failure, so a timer tick cannot
change the report: one arriving on a nearly full stack would fault first.

All cases run even if one fails, and the target fails if any did. An
unknown `selftest=` value panics rather than booting normally, so a typo in
a test configuration cannot pass silently.

The harness was checked against the wrong expectation: booting the
`fault-ud` image as `--case fault-pf`, and the `fault-gp` image as
`--case shell`, both fail with exit status 1. Disabling the double-free
check in `pmm_free_page()` makes the `pmm-double-free` case fail with
`self-test fault did not occur`. Mapping text writable and data
executable makes `vmm-write-text` and `vmm-exec-data` fail. Mapping the
guard page under the IST1 stack makes the overflow run one page further
(`rsp=0xffffe00000020000`), and `ist-stack-overflow` fails.

## Continuous integration

`.github/workflows/ci.yml` runs on every push to `main`, on pull requests,
and on manual dispatch. It uses `ubuntu-24.04`, the same distribution as the
WSL2 development environment, and runs the formatting check, the unit
tests, the build, the boot test and the fault-injection tests, in that
order. The ISO, the kernel ELF and every `build/boot_test_*.log` are
uploaded as the `aureon-os-boot` artifact, also when a step fails.
