# Boot Process

This describes the boot path as implemented so far (Milestone 0.1 and the
Milestone 0.2 work on the GDT, TSS and IDT) and verified
in QEMU 8.2.2 with OVMF (edk2 2024.02) and Limine 11.2.1.

This document follows AUREON OS from power-on to `kmain()`, and explains
which component is responsible for each step.

## Overview

```
 Power on
    │
    ▼
 UEFI firmware (OVMF in QEMU)
    │  initialises hardware, finds a bootable device,
    │  loads \EFI\BOOT\BOOTX64.EFI from the EFI system partition
    ▼
 Limine (BOOTX64.EFI)
    │  reads /boot/limine/limine.conf
    │  loads /boot/aureon-kernel.elf, scans it for requests,
    │  builds page tables, exits UEFI boot services,
    │  enters 64-bit long mode and jumps to the ELF entry point
    ▼
 kmain()  (kernel/main.c)
    │  initialises COM1, prints the banner,
    │  checks the base revision was accepted, logs the command line,
    │  installs the kernel's own GDT, TSS and IDT and verifies each,
    │  reads the memory map, sets up and tests the page allocator,
    │  switches to its own page tables and tests them
    ▼
 kmain_on_kernel_stack()  (on the kernel's own guarded stack)
    │  frees the bootloader's memory,
    │  runs a fault self-test if selftest=<case> was given
    ▼
 cpu_halt_forever()
```

## 1. UEFI firmware

UEFI firmware replaces the legacy BIOS. In QEMU it is **OVMF**, an EDK II
build for virtual machines, supplied as two flash images:

- `OVMF_CODE_4M.fd`: the firmware itself, mapped read-only.
- `OVMF_VARS_4M.fd`: NVRAM for boot variables, which the firmware writes to
  on every boot. The system copy is never modified: `make run` and
  `make debug` use `build/ovmf_vars.fd`, and the QEMU tests give each boot
  its own temporary copy, so an interrupted run cannot leave a corrupt store
  behind for the next one.

With no boot entries configured, the firmware follows the *removable media*
convention: it looks for `\EFI\BOOT\BOOTX64.EFI` on an EFI system partition
(a FAT filesystem) and executes it. On our ISO, xorriso embeds the system
partition image (`limine-uefi-cd.bin`) and records it as the El Torito
UEFI boot image.

AUREON OS currently supports **UEFI boot only**. Legacy BIOS boot is
deliberately not configured, to keep one well-tested path.

## 2. Limine

[Limine](https://github.com/limine-bootloader/limine) is a modern bootloader
that implements its own *Limine boot protocol*. It was chosen over writing a
custom UEFI loader because the hard, error-prone work (switching to long
mode, building page tables, retrieving the memory map, exiting boot
services) is done by a mature, well-specified implementation. The kernel can
then start at a clean, documented machine state.

Limine:

1. Reads `limine.conf` (ours: `boot/limine.conf`, copied to
   `/boot/limine/limine.conf`).
2. Loads the kernel ELF named by `path:` and maps each `PT_LOAD` segment at
   its linked virtual address (`0xffffffff80000000` and up) with the
   permissions in its program header.
3. Scans the kernel image between the **request markers** for **request**
   structures. Each request has a unique 64-bit ID; Limine fills in a
   response pointer for every request it supports. The kernel makes four:
   the *executable command line*, which is the `cmdline:` option of the boot
   entry (empty in `boot/limine.conf`; the fault-injection test images set
   `selftest=<case>`), the *memory map* and the *HHDM* offset (see
   [MEMORY.md](../memory/MEMORY.md)), and the *executable address*, where the kernel
   was loaded (see [VIRTUAL_MEMORY.md](../memory/VIRTUAL_MEMORY.md)). Responses live
   in bootloader-reclaimable memory, so the kernel reads none after it
   frees that memory.
4. Builds page tables containing the kernel mapping and the *higher-half
   direct map* (HHDM) of physical memory, then calls `ExitBootServices`.
   From then on, UEFI services are no longer available.
5. Jumps to the ELF entry point (`kmain`).

### Base revision

The kernel embeds a **base revision tag** requesting revision 6. Base
revisions change global protocol behaviour. If Limine supports the
requested revision, it sets the tag's last element to 0, which the kernel
checks with `LIMINE_BASE_REVISION_SUPPORTED()`. Revision 6 is the newest in
the pinned protocol header. Revisions 5 and later fix the x86_64 entry state
more strictly (see below).

## 3. Machine state at entry (x86_64, base revision ≥ 5)

Guaranteed by the Limine protocol specification:

| Item | State |
|------|-------|
| CPU mode | 64-bit long mode, paging on (4-level unless 5-level requested) |
| `RFLAGS` | `0x2`: interrupts disabled (`IF=0`), direction flag clear |
| `CS` / data segments | `0x28` / `0x30` in a Limine-provided GDT |
| GDT | In bootloader-reclaimable memory. The kernel replaces it with its own right after the base revision check (see [INTERRUPTS.md](INTERRUPTS.md)) |
| IDT | **None loaded** (base 0, limit 0). Until the kernel loads its own, any exception triple-faults, which resets the machine |
| `RSP` | Top of a stack of at least 64 KiB in bootloader-reclaimable memory, with a return address of 0 pushed. The kernel moves to its own stack before freeing that memory |
| Legacy PIC | All IRQs masked |
| NX | Enabled in `EFER` if the CPU supports it |
| Other GPRs | Zero |

Implications for the kernel today:

- `kmain()` must never return (the return address is 0).
- Before the IDT is loaded (step 6 below), any CPU exception resets the
  machine. With QEMU's `-no-reboot`, it exits instead; the integration test
  detects that. After it, exceptions are reported and the kernel panics.
- Interrupts stay disabled: the IDT has no gates for hardware interrupts
  yet.

## 4. Kernel image layout

Defined by `arch/x86_64/linker.ld`:

| Segment | Permissions | Contents |
|---------|-------------|----------|
| `limine_requests` | R W | Request markers, base revision tag, requests |
| `text` | R X | Code |
| `rodata` | R | Constants, string literals, build ID |
| `data` | R W | `.data`, `.bss` (zeroed by Limine) |

Each segment is page-aligned, so no page is both writable and executable.

## 5. `kmain()`

1. Initialise COM1 (`uart16550_init`). It needs nothing from the bootloader,
   so it comes first and can report every later failure. If the loopback
   self-test fails, all serial writes become no-ops instead of hanging.
2. Print `AUREON OS <version>`.
3. Verify the base revision was accepted. If not, panic.
4. Log the kernel command line from Limine (`[boot] command line: "..."`).
   It is untrusted input, so at most 200 characters are echoed, and any
   byte that is not printable ASCII is shown as `?`.
5. Install the kernel's own GDT (`gdt_init`), then read every segment
   register back from the CPU and print the selectors. If any doesn't match
   the kernel GDT, panic. See
   [INTERRUPTS.md](INTERRUPTS.md).
6. Install the TSS (`tss_init`), with IST stacks for the double fault, NMI
   and machine check handlers. Then confirm the CPU accepted it: the task
   register must read `0x28`, and the CPU must have marked the TSS
   descriptor busy. Otherwise panic.
7. Install the IDT (`idt_init`) with gates for the 32 CPU exceptions and
   the 16 IRQ vectors, and confirm with `SIDT` that the CPU uses it. Move
   the legacy PICs' IRQs to vectors `0x20`–`0x2f`, all masked, and check
   the mask registers. Then run `INT3` once and check that the handler ran
   and that registers survived the round trip. See
   [INTERRUPTS.md](INTERRUPTS.md).
8. Log the HHDM offset and the memory map, set up the physical memory
   manager, then allocate, write, verify and free two pages. A missing memory
   map or HHDM, or no usable memory, panics. See [MEMORY.md](../memory/MEMORY.md).
9. Build the kernel's own page tables (kernel image W^X plus the HHDM),
   check that they map everything the kernel uses exactly as Limine's did,
   load them into CR3, and test them. Then replace the early IST stacks
   with mapped ones that have guard pages. See
   [VIRTUAL_MEMORY.md](../memory/VIRTUAL_MEMORY.md). Set up the kernel heap and
   test it ([HEAP.md](../memory/HEAP.md)). Map the framebuffer and start the text
   console on it ([FRAMEBUFFER.md](FRAMEBUFFER.md)).
10. Map a 64 KiB kernel stack with an unmapped guard page below it, and
    continue on it in `kmain_on_kernel_stack()`.
11. Free all bootloader-reclaimable memory. No Limine response is read
    after this.
12. Put the local APIC in virtual wire mode, so PIC interrupts reach the
    CPU; start the PIT at 100 Hz on IRQ 0; enable interrupts and wait for
    10 ticks, panicking if they do not come. See [TIMER.md](TIMER.md).
    Then set up the PS/2 controller and keyboard on IRQ 1; without one,
    boot logs why and goes on. See [KEYBOARD.md](KEYBOARD.md).
    Scan the PCI bus, list each function found and start their drivers
    ([PCI.md](PCI.md)).
13. If the command line has `selftest=<case>`, disable interrupts and
    trigger that failure on purpose (`kernel/selftest.c`); it must end in
    the case's report and a panic. An unknown case also panics.
14. Print the completion line. With a keyboard, start the shell (see
    [SHELL.md](../SHELL.md)); without one, idle. Either way the CPU sleeps
    with `sti; hlt` between interrupts, and the timer keeps ticking.

A *panic* (`kernel/panic.c`) prints `[panic] KERNEL PANIC: <reason>` and
`[panic] system halted`, then halts the CPU for good.

## Observed serial output

From `make test` (QEMU 8.2.2, OVMF, Limine 11.2.1):

```
BdsDxe: loading Boot0001 "UEFI QEMU DVD-ROM QM00005 " from PciRoot(0x0)/Pci(0x1F,0x2)/Sata(0x2,0xFFFF,0x0)
BdsDxe: starting Boot0001 "UEFI QEMU DVD-ROM QM00005 " from PciRoot(0x0)/Pci(0x1F,0x2)/Sata(0x2,0xFFFF,0x0)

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
...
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
aureon> echo Hello, World!
Hello, World!
```

The last two lines show a command typed into the shell (the test types a
whole session; see [SHELL.md](../SHELL.md)). The `BdsDxe` lines come from
OVMF's boot manager selecting the virtual DVD.
Limine prints nothing because `timeout: 0` skips its menu.

## Files

| File | Role |
|------|------|
| `boot/limine.conf` | Bootloader configuration |
| `arch/x86_64/linker.ld` | Kernel virtual layout and segment permissions |
| `kernel/main.c` | Limine requests and the entry point |
| `kernel/cmdline.c` | Kernel command line parsing |
| `kernel/selftest.c` | Fault injection for `selftest=<case>` |
| `kernel/panic.c` | `panic()` |
| `mm/memmap.c` | Memory map logging |
| `mm/pmm.c`, `mm/page_bitmap.c` | Physical page allocator |
| `mm/vmm.c`, `mm/page_table.c` | Kernel page tables and kernel stack |
| `arch/x86_64/pic.c`, `lapic.c`, `irq.c` | Legacy PICs, local APIC virtual wire mode, IRQ dispatch |
| `drivers/timer/pit.c` | 100 Hz timer tick |
| `drivers/input/i8042.c`, `keyboard.c`, `scancode.c` | PS/2 controller, keyboard driver, scancode decoding |
| `drivers/pci/pci.c`, `pci_class.c` | PCI bus scan, class names and descriptions |
| `kernel/ui/shell.c`, `lib/text/args.c` | The shell and its argument splitting |
| `drivers/video/framebuffer.c`, `font.c`, `text_grid.c`, `fb_console.c` | Framebuffer, font, and the text console on screen |
| `kernel/ui/console.c` | The shell's output to serial and screen |
| `drivers/serial/uart16550.c` | COM1 output |
| `Makefile` | Builds the ELF and the ISO |
