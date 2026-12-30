# Security

What AUREON OS protects against, how, and what it does not. It is a
hobby and teaching system: nothing here has been reviewed by anyone but
its authors, and it should not be trusted with anything valuable.

## What is trusted

| Source | Trusted? |
|---|---|
| The person at the keyboard | As the user they log in as; as root while root has no password. Anyone who can take the disk out, or start the machine from another one, can read it: nothing is encrypted. |
| The kernel and the bootloader | Fully. There is no secure boot or signature check. |
| User programs (ELF files in `/bin`, on the disk, or downloaded) | No. A program must not be able to read or change the kernel, another program, or anything outside its own memory, except through system calls. |
| Disk contents (FAT volumes) | No. A crafted or damaged volume must not corrupt kernel memory or write outside itself. |
| Network traffic | No. Packets from other hosts must not corrupt memory, and must not be able to take over the stack's state cheaply. |
| Hardware (cards, ACPI tables) | Partly. The network drivers check the frame lengths the cards report before copying; the ACPI root table and FADT are checked (signature, checksum); the AML interpreter (`lib/acpi/aml.c`) limits nesting to 64 levels and its loops and sleeps to one budget per call, and is fuzzed with mutated tables under ASan/UBSan (`tests/unit/test_aml.c`); AML `SystemMemory` accesses to RAM the kernel uses are refused. AML can still drive I/O ports and PCI configuration space, as firmware must. |

## Kernel memory protections

- **W^X kernel image:** code is mapped read-only and executable, data and
  read-only data non-executable (`mm/vmm.c`; the boot log says
  `mapped W^X`). The direct map of physical memory (HHDM) is
  non-executable. The fault tests `vmm-write-text` and `vmm-exec-data`
  check both.
- **Guard pages:** every kernel thread stack, the boot stack, the
  exception (IST) stacks and every `vmm_alloc_pages` allocation sit above
  an unmapped page, so an overflow faults instead of overwriting a
  neighbour (`kernel-stack-overflow`, `ist-stack-overflow`,
  `vmm-alloc-guard`).
- **Heap checks:** each heap block header carries a check value derived
  from its address and size. `kfree` panics on a pointer that is not from
  the heap, a corrupted header (as an overflow from the block before
  leaves it), or a double free (`heap-bad-free`, `heap-overflow`,
  `heap-double-free`). Freed memory is overwritten with an invalid address, so
  a stale pointer read from it faults, and old contents do not linger
  (`test_heap`). The physical page allocator panics on a double
  free (`pmm-double-free`).
- **SMEP:** where the processor has it, ring 0 cannot run code in user
  pages (`smep`).
- **SMAP:** where the processor has it, ring 0 cannot read or write user
  pages at all, except inside `kernel/process/usercopy.c`, which opens access with
  STAC for its checked copies and closes it with CLAC. A program can set
  RFLAGS.AC with POPF, so every interrupt entry clears it (`smap`).
- **UMIP:** where the processor has it, a program that asks for the address
  of the kernel's interrupt or descriptor tables (SIDT, SGDT, SLDT, STR) or
  for CR0 (SMSW) is ended with a general protection fault (`fault tables`).
- **Stack protector:** the kernel is built with `-fstack-protector-strong`;
  the canary is random from `kernel/random.c`, set first thing in `kmain`,
  and an overwritten canary panics in `__stack_chk_fail` (`stack-smash`).
  Programs are not built with it.
- **Locking:** kernel structures shared between threads (the VFS tree, the
  network stack) are guarded by mutexes with owners; a thread that unlocks
  a mutex it does not hold panics (`mutex-not-owner`). The page and heap
  allocators run with interrupts off. A thread killed while it holds a
  mutex ends only when it lets go of it.

The allocators are guarded by spinlocks, which hold with several CPUs
(`make test-smp` allocates from four at once). The other CPUs get the boot
CPU's CR0 and CR4 (write protection, SMEP, SMAP, UMIP), its no-execute setting,
and their own guarded kernel and IST stacks; they run threads and
programs as it does.

## Programs

Each program runs in ring 3, in its own address space, with one thread:

- **Address space:** the lower half holds only the program's pages; the
  kernel half is present in every address space but supervisor-only.
  Page 0 is never mapped, so a NULL pointer faults.
- **Loading** (`lib/elf.c`, `kernel/process/process.c`): only 64-bit x86-64
  executables are accepted. Every segment must lie within the file, in the
  user half at or above 0x1000, without overflow; no two segments may share
  a page; the entry point must be in an executable segment; and a segment
  that is both writable and executable is refused (W^X for programs).
  Non-executable segments are mapped NX.
- **Stack:** 64 KiB, non-executable, with nothing mapped right below it.
  Arguments go at its top: at most 31 of them and 3072 bytes in all.
- **Address randomization (ASLR):** each program's stack top is a random
  number of pages (16 bits) below `0x7ffffffff000`, and its `mmap`
  regions start a random number of pages (24 bits) above
  `0x100000000000`, from `kernel/random.c`. `memtest aslr` checks that
  two runs differ in all three. Programs are static PIEs: the kernel loads
  them at a random page (28 bits) above `0x200000000000`, and `crt0.c`
  relocates the pointers in their data. An executable linked at a fixed
  address (`ET_EXEC`) still runs, where it asks to.
- **A user's share** (root excepted): 16 threads (programs and shell jobs),
  64 MiB in all their programs (image, stack and `mmap` regions), 16 MiB of files and
  directories kept in memory (`/tmp`, `/home`). Past it a program does not
  start, a page fault ends the program, or a write says "no space left"
  (`memtest share`, `make test-users`).
- **Memory from `mmap`:** zeroed, writable and non-executable; at most
  32 MiB present per program, its image and stack included, so one program
  cannot take all memory. A program file that needs more does not start
  (`fault images`).
- **Shared memory** (`share`, `spawn_shared`) goes only from a program to one it
  starts: a region has no name or number that another could ask for. It is
  never executable, and is freed when the last program that has it ends. What
  the kernel reads from a program it reads once, into its own memory, since
  another program may now change it meanwhile.
- **Windows** (`user/lib/window.h`): `desk` shares one region with each program it
  starts, takes only pixels, a flag and a counter from it, and checks the
  counter; it never waits for a program (`fault window` writes nonsense there,
  floods its output and hangs). A program that `desk` itself started has its
  rights, and may ask it for things through the region: its own title, opening a
  file, the theme, ending a program that `desk` started. The text is copied once
  and only then looked at. From a terminal's window nothing is taken, since a
  shell lends that to programs that may have fewer rights (`sandbox`).
- **Turning the machine off** (`power`) is for the program that has the screen, which
  the person at the machine sees; not for one in the background or in a window of
  `desk`, nor for one that gave up the screen (`fault power`).
- **What was copied** in `desk` goes to the programs it started itself, never
  to a shell's window, which any program may have. Control characters are taken
  out before it is typed into a terminal.
- **The locked screen**: `desk` draws nothing else and passes no key or click
  on. The kernel compares the password (`password`, only for the program that has
  the screen, a second a wrong guess), and Ctrl+C, on the keyboard or the serial
  port, does not end the program that has the screen while it is locked, or the
  shell would be open behind it. Programs that already run go on.
- **The last page of the lower half** (`0x7ffffffff000`) is never mapped. A
  system call in its last two bytes would have to return to
  `0x800000000000`; that is not an address, and `iretq` would fault in the
  kernel instead of in the program.
- **Giving up rights** (`SYS_RESTRICT`): a program can drop, for itself or
  for the programs it starts, the right to change files, to use the network,
  to start programs, to take the screen or, as root, to use files that not
  every user may. Nothing gives a right back, and children inherit
  what is missing. Descriptors already open stay usable. `sandbox program`
  runs one without any of the four (`-w`, `-n`, `-s` leave it one). It
  limits what a program may change, not what it may read; a program started
  without `sandbox` has every right.
- **The screen and the keys** (`kernel/ui/screen.h`, `process_in_front()`): only
  the program the shell waits for, and what it started, gets the keys typed
  and may take the screen, clear it or move its cursor; what runs in the
  background can only add text, so it cannot imitate a login or read a
  password. When the program in front
  ends, the screen is taken from whatever it left running. Without the
  screen `draw` and `event` are refused; pixels are copied by the kernel, the
  framebuffer is mapped into no program.
- **Faults:** a CPU exception in ring 3 ends the program with status 139
  and a line on the console; the kernel carries on. An NMI, a double fault
  or a machine check is not the program's doing: it stops the kernel,
  whatever was running (`make test-nmi`).
- **Ending:** Ctrl+C (status 130) and `kill` (status 137) end a program at
  its next return to user mode.

## Users and files

- **Off until asked for:** with no accounts the machine starts as root, as
  before. `passwd` gives root a password; from then on it asks for a name
  and password at boot and after `logout`. `adduser` and `deluser` are
  root's; an id is never given out twice.
- **Passwords** are kept as PBKDF2-HMAC-SHA256, 50,000 rounds, with a
  random 16-byte salt each, in `/disk/etc/accounts`, which only root can
  read. A wrong guess costs a second; an unknown name takes as long as a
  known one. A damaged file lets nobody in. Without a disk that can
  be written accounts last until the machine stops; those on an ext2 disk
  that is read-only still count.
- **Identity** is the thread's (`sched_current_uid()`), inherited by every
  thread and program it starts; no call changes a program's.
- **Files** have an owner and permission bits, checked in `permit()` in
  `kernel/fs/vfs.c`, which every file operation of the shell, the desktop and
  programs goes through: by path on each call, for an open file when it is
  opened, as in POSIX (a later `chmod` does not close it).
  `/tmp` is sticky. On FAT, `/disk/etc` is root's alone, `/disk/home/NAME`
  is NAME's alone and the rest is root's to change and everyone's to read,
  in any spelling of the case. ext2 uses its own owners and bits.
- **Root only:** `format`, `mount`, `umount`, `checkfs`, `install`, setting
  the time zone, `chown`, and ending another user's threads.
- **Leaving an account** ends all of its threads before a password is
  typed, since a program left behind could read the keyboard, and clears
  the screen, history, variables and aliases. The change of user waits for
  the whole line or script to end, so none of it runs as the next user.

## System calls

Programs call the kernel with `int 0x80`, the only interrupt vector ring 3
may raise (the others are DPL 0, so `int n` on them faults and ends the
program). `syscall_dispatch` refuses a call that did not come from ring 3.
See `kernel/process/syscall.h` for the calls.

Every pointer a program passes is checked by `user_range()` before use:
the whole range must be in the program's own user pages, and writable for
a write. The kernel then copies through `copy_from_user`,
`copy_to_user` and `copy_string_from_user`; it never hands the file
system or the console a pointer into the program's memory. Paths are
copied with a length limit and made canonical before use. A program has
one thread, and only a call of its own unmaps its memory, so nothing can
take its pages away between the check and the copy.

## Disks

`lib/fs/fat.c` treats a volume as untrusted. All sector numbers are checked
against the device's size, cluster numbers against the volume's cluster
count (on reads and on writes: a bad number is reported as `corrupt`,
before anything is written), and cluster chains are walked with a bound
on their length, so a loop ends. Long names are length-checked.
`checkfs` (and `fsck-aureon` on the build machine) reports lost clusters,
cross-links, bad chains and size mismatches.

### Losing power while writing

FAT has no journal, so a change cut short cannot be undone or finished
at the next mount. Instead, each change is written in an order that keeps
the volume sound wherever it stops, with the cache written out at each
step that matters:

| Change | Order on the disk |
|---|---|
| Write or append | data and cluster chain, then the directory entry's size and first cluster |
| Replace a file | the entry emptied, then the old clusters freed, then as above |
| Remove | the entry marked free, then its clusters freed |
| Make a directory, or grow one | the new cluster zeroed, then linked into a chain, then named in its parent |

So after a crash no entry points at freed or unwritten clusters, no two
files share a cluster, and a file holds either its old content or its new.
The worst left behind is clusters that nothing uses ("lost"), and a file
whose chain is longer than its size; `checkfs -f` frees the lost clusters.
This assumes a single sector write is atomic, as it is on disks. Disks keep
finished writes in a cache of their own and may put them on the medium in
any order, so at each step above the disk is told to flush that cache
(ATA FLUSH CACHE EXT, NVMe Flush) before the next is written.

On FAT16 and FAT32, a change also turns off the volume's "cleanly
unmounted" bit (in entry 1 of the FAT) before it starts, and turns it back
on after the last write. A volume mounted with the bit off says so at boot
(`[fs] /disk: not cleanly unmounted ... run checkfs -f`) and stays marked
until `checkfs -f` has repaired it. FAT12 has no such bit.

`tests/unit/test_fat.c` checks this by cutting each kind of change (append,
replace, replace below its directory, create, make a directory, remove,
grow a directory) after every possible number of writes, on FAT32, FAT16
and FAT12 images, and checking the volume after each cut; and again with an
arbitrary part of what the disk had not flushed lost as well.

**ext2** has no journal either, and is written in the same manner
(`lib/fs/ext2.c`): what a change allocates and writes first, then the inode or
the directory entry that leads to it, in one block, then what it frees. New
pointers to an existing file's blocks go into copies of the blocks of
pointers, so that replacing a file or adding to it is done or not done as a
whole; only writing over a file's middle can be left half done. The
superblock says "not clean" from before a change until after it. A volume
found so is mounted read-only, as is one that a write failed on, until
`e2fsck` has checked it on another system: AUREON OS has no check of its own
for ext2. A volume with a feature that a writer would have to know (metadata
checksums, for one) is read-only too. `tests/unit/test_ext2.c` cuts changes
short as above, has `e2fsck` look at every result, and writes to damaged
volumes.

## Network

See [NETWORKING.md](io/NETWORKING.md) for the details. In short:

- Every parser (Ethernet, ARP, IPv4, ICMP, UDP, TCP and its options, DHCP,
  DNS, HTTP) checks each length against the data it has; IP fragments are
  dropped.
- TCP initial sequence numbers and local ports, DNS query ids and ports
  and DHCP transaction ids are random (`kernel/random.c`), as are the
  stack canary, ASLR offsets and `/dev/random`: one ChaCha20 generator
  (RFC 8439, with fast key erasure), seeded by SHA-256 over RDRAND output
  and TSC samples and reseeded from RDRAND every 1024 calls. Without
  RDRAND only the TSC samples seed it, which is not cryptographic.
- A TCP reset must carry the exact expected sequence number. Half-open
  connections are dropped after 5 s, and at most half the connection
  slots may wait to be accepted.
- The ARP cache adds new entries only from packets addressed to us, and
  never believes a claim to our own address.
- Pings to the broadcast address are not answered.
- TCP takes only segments sent to our own address, from an address that can be
  one host's: a SYN to the broadcast address gets no answer and no slot.
- `httpd` serves only files inside the directory it was given. It runs in
  user mode as the user who started it, and once it listens it can no
  longer change files, start programs or open connections. Run by root it
  also gives up root's files (`DENY_ROOT`): what not every user may read,
  `/disk/etc/accounts` for one, is refused.

## Known weaknesses

- **The disk's quota is a half of it for each user** (root has none; on FAT
  the home counts, on ext2 every file the user owns), so
  two users can still fill it between them. Kernel memory behind
  pipes, sockets and open files is limited per program only.
- **No groups;** the group's permission bits are kept and shown, and allow
  nobody anything. The execute bit of files is not checked: a program that
  can be read can be run.
- **FAT keeps no owners,** so a user cannot share a file on a FAT disk or
  change who may read it. On ext2 they can.
- **Partial address randomization:** everything of a program is
  randomized, but the kernel loads at a fixed address.
- **No encryption:** no TLS; HTTP, DNS and DHCP are in clear text and DHCP
  and ARP answers can be forged by a host on the same network.
- **Randomness without RDRAND** is not cryptographic.
- **No journal:** a write cut short leaves the volume sound, but the
  change is lost, and lost clusters remain until `checkfs -f`.
- **Hardware is trusted** to do DMA only where the kernel asks, unless the
  machine has an Intel IOMMU: then a device reaches only the memory its
  driver gave it ([PCI.md](hardware/PCI.md#dma-isolation)). AMD's IOMMU is not
  supported, and interrupts that devices send are not checked.

## How it is tested

- Host unit tests for the parsers and allocators run under AddressSanitizer
  and UBSan (`make unit-test`), malformed inputs included.
- `make test` boots the system and runs user programs, including one that
  faults on purpose.
- `make test-faults` boots it 23 more times, each with `selftest=<case>`,
  and checks that the kernel catches the fault: the cases named above.
  See [TESTING.md](TESTING.md).

## Reporting a problem

There is no private channel yet: open an issue on the repository.
