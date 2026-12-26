# Beyond Windows: the way to AUREON 1.0

The strategy: which milestones lead from today's kernel to a desktop someone
can use every day, in which order, and how to tell that one is reached.
[ROADMAP.md](ROADMAP.md) has the engineering items and findings of now;
[ENGINEERING_AUDIT.md](ENGINEERING_AUDIT.md) what the last audit left open.

The milestones are proposals. The version is **0.1.0-dev**, and nothing below
is done unless it says so.

## Where it stands (2026-12-26)

| Area | There, and tested in QEMU | Missing for a desktop |
|---|---|---|
| Kernel | Preemptive SMP scheduler with per-CPU queues, W^X, SMEP/SMAP, ASLR, demand paging, VT-d | `fork` or threads in programs, swapping, NUMA (no use for it yet) |
| Programs | ELF programs in ring 3, pipes, sockets, `restrict`, accounts, quotas | IPC beyond pipes and memory shared with a child, services, libraries |
| Desktop | `desk` in ring 3 (terminals, files, calculator, windows for programs it starts); a larger one in ring 0 | Windows of any size, a toolkit, several resolutions |
| Files | RAM, FAT, ext2 with writes | A journal, making and checking ext2 here, USB disks |
| Network | IPv4, TCP, UDP, DNS, DHCP, HTTP | IPv6, TLS, a firewall, Wi-Fi |
| Hardware | AHCI, NVMe, xHCI keyboards and mice, e1000(e), virtio-net | GPU, audio, sleep, **any test on a real machine** |

The last line is the largest risk: every claim here is about QEMU with OVMF.

## Rules for every milestone

- A milestone is reached when its acceptance criteria run in `make` targets
  and in CI, not when the code is written.
- New services run in ring 3. The kernel grows only by what they cannot do
  themselves.
- "Works on hardware" names the machine it was tried on.
- A number is given with the command that measures it.

## 0.2x: kernel maturity and security

- **Objectives:** no known way for a user to stop the machine or pass its
  permissions; the disk survives a power loss.
- **Required components:** the kernel shell read in full; one shared
  permission check for every file system; block request queue.
- **Dependencies:** none.
- **Engineering tasks:** finish the audit; device interrupts spread over CPUs
  (finding F4); an event log for refused logins and faults; first boots on
  two real PCs.
- **Testing:** fuzzing of every system call as an ordinary user under SMP;
  power loss at every write (done for FAT and ext2).
- **Acceptance:** no open finding above low; `fuzz` runs an hour on 8 CPUs;
  boot to the prompt on two named PCs.
- **Risks:** real firmware and AML differ from OVMF's.

## 0.3x: user-space architecture and desktop foundations

- **Objectives:** the desktop leaves the kernel. A crash in it costs its
  windows, not the machine.
- **Required components:** shared memory between programs; messages with
  descriptors in them; a service manager; `desk` as a window server.
- **Dependencies:** 0.2x.
- **Engineering tasks:** a window for any program (it draws in shared memory,
  `desk` puts it on the screen); `init` restarts services; what
  `kernel/desktop.c` still has beyond `desk`, then its removal; `/bin/sh` as
  the shell that boots, the kernel's as recovery console.
- **Testing:** kill `desk` and each service at random points; the console
  must come back every time.
- **Acceptance:** `kernel/desktop.c` is gone; two programs have windows at
  once; a crash of either leaves the other running.
- **Risks:** message and window interfaces are hard to change later: keep them
  marked unstable until 0.5x.

## 0.4x: native graphics and UI toolkit

- **Objectives:** programs that look and behave alike, on any screen size.
- **Required components:** a toolkit library (text, buttons, lists, menus,
  themes); scalable fonts; damage tracking.
- **Dependencies:** windows for programs (0.3x).
- **Engineering tasks:** resizing, snapping, virtual desktops, notifications;
  settings, editor and file manager on the toolkit; virtio-gpu as the first
  GPU driver, for resolutions.
- **Testing:** pictures compared pixel by pixel, as `DesktopCheck` does now;
  time from a key to its pixels.
- **Acceptance:** every bundled application uses the toolkit; key to pixel in
  under 50 ms at 1080p, measured.
- **Risks:** drivers for real GPUs are each a project of their own. Drawing on
  the CPU stays the supported way until one exists.

## 0.5x: application ecosystem and package manager

- **Objectives:** someone else can write, ship and install a program.
- **Required components:** a stable system call ABI and C library; signature
  checks; packages; permissions that the user grants, sees and takes back.
- **Dependencies:** 0.3x messages, 0.4x toolkit, TLS or signed downloads.
- **Engineering tasks:** a package format with files, version and rights
  asked for (built on `restrict`); install, remove, update, roll back; SDK
  documents and examples.
- **Testing:** changed, cut short and older packages are refused; a power loss
  during an update leaves the old or the new version.
- **Acceptance:** a program built outside this tree is installed, asks for the
  network, is refused it and goes on.
- **Risks:** keeping signing keys safe is a matter of procedure, not code. The
  license allows no use by others yet: an ecosystem needs that decided by the
  copyright holder.

## 0.6x: hardware and multimedia maturity

- **Objectives:** ordinary PCs work without a list of exceptions.
- **Required components:** USB hubs and storage, HD Audio, sleep and resume,
  a wired driver for common Realtek and Intel chips; then Wi-Fi.
- **Dependencies:** 0.2x real-hardware boots.
- **Engineering tasks:** the above, one driver at a time; audio mixing in a
  service; a compatibility table with tested machines.
- **Testing:** each driver with a QEMU device where there is one, and a list of
  steps for a person at real hardware where there is not.
- **Acceptance:** five named PCs boot, sleep, wake, play sound and get online.
- **Risks:** Wi-Fi needs firmware files and WPA; many chips lack documents.

## 0.7x: AI integration and automation

- **Objectives:** help that is asked for, off until switched on.
- **Required components:** the settings and search interfaces it uses, which
  must be useful without it; an approval dialog no program can imitate.
- **Dependencies:** 0.5x permissions, TLS for a remote model.
- **Engineering tasks:** a service in ring 3 with a fixed list of actions; no
  shell and no kernel access; each change shown and approved; a log of what
  was done; a local model if memory and floating-point speed allow.
- **Testing:** text in files and web pages that tries to give it orders must
  cause no action.
- **Acceptance:** removing the package leaves every other feature working.
- **Risks:** hostile text cannot be fully told from orders; so the limit is
  what the service may do, not what it understands.

## 0.8x: compatibility and daily use

- **Objectives:** the programs people need, a browser above all.
- **Required components:** threads, `poll`, memory-mapped files, a POSIX-like
  C library; IPv6.
- **Dependencies:** 0.4x to 0.6x.
- **Engineering tasks:** port programs by source first; then study running
  static Linux programs by translating their system calls. Windows programs
  are research only.
- **Testing:** the test suites of the ported programs.
- **Acceptance:** one maintainer works in it for a month; what stopped them is
  published.
- **Risks:** a modern browser is larger than this whole system. This milestone
  is the least certain.

## 0.9x: stability and release preparation

- **Objectives:** nothing new; what is there keeps working.
- **Required components:** an installer that keeps other systems' disks
  intact; signed updates with a way back; crash reports the user can read.
- **Dependencies:** all before.
- **Engineering tasks:** fix, measure, document, freeze the ABI.
- **Testing:** 30 days of uptime under load; updates from every 0.9 version.
- **Acceptance:** no known loss of data and no open finding above low for 60
  days.
- **Risks:** pressure to add features.

## 1.0: stable public release

- **Objectives:** a system its makers recommend to others, with its limits
  written down.
- **Required components:** the 0.9x ones; supported machines, a security
  contact, a support period.
- **Dependencies:** a 0.9 version that met its criteria; an outside security
  review.
- **Engineering tasks:** the review's findings; release notes.
- **Testing:** every suite, on every machine of the list.
- **Acceptance:** installed and used for two weeks by ten people who did not
  build it.
- **Risks:** support costs more time than writing it did.

## Next

0.3x has begun beside 0.2x: programs share memory with those they start, and
`desk` shows windows of programs (`paint`). Next: windows of other sizes, and
for programs started in a terminal; then the kernel desktop's windows, one
after another, as programs.
