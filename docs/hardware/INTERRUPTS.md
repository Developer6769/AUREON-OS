# Descriptor Tables and Interrupts

Milestone 0.2 sets up the CPU structures the kernel needs before it can
safely handle exceptions and interrupts; Milestone 0.6 adds hardware
interrupts. This document covers what is implemented so far.

| Component | Status |
|-----------|--------|
| GDT (Global Descriptor Table) | **Implemented and verified** |
| TSS (Task State Segment) | **Implemented and verified** |
| IDT (Interrupt Descriptor Table) | **Implemented and verified** |
| CPU exception handlers | **Implemented and verified** (report and panic) |
| Legacy PICs, remapped to vectors 0x20-0x2f | **Implemented and verified** |
| Local APIC in virtual wire mode (from boot until the I/O APIC takes over) | **Implemented and verified** |
| IRQ dispatch, spurious IRQs, EOI | **Implemented and verified** |
| I/O APIC: ISA IRQs routed from the MADT, PICs masked | **Implemented and verified** (boot test) |
| LAPIC timer on vector 0x30 (IRQ 16), the tick | **Implemented and verified** (boot test) |
| MSI: the e1000e's on vector 0x31 (IRQ 17), to this CPU's LAPIC (`pci_enable_msi()`) | **Implemented and verified** (boot test: `netstat` counts them) |
| MSI: the AHCI controller's on vector 0x32 (IRQ 18) | **Implemented and verified** (boot test: `disk` counts them) |
| IPIs between CPUs on vector 0x33 (IRQ 19): wake an AP for work, TLB shootdown, stop on panic (`lapic_send_ipi()`, fixed delivery) | **Implemented and verified** (`make test-smp`) |
| The NVMe controller's MSI-X (or MSI) on vector 0x36 (IRQ 22) | **Implemented and verified** (`make test-nvme`) |
| The USB controller's MSI or MSI-X on vector 0x35 (IRQ 21) | **Implemented and verified** (`make test-usb`) |
| The IOMMU's report of a blocked device access on vector 0x34 (IRQ 20) | **Implemented and verified** (`make test-iommu`) |
| virtio-net's MSI-X, received frames | **Implemented and verified** (`make test-virtio`) |

## The GDT

### Why the kernel needs its own GDT

In 64-bit mode, segmentation is mostly disabled: the CPU ignores segment
base and limit for code and data. The GDT is still required, because:

- the **code segment descriptor** decides whether code runs as 64-bit, and at
  which privilege level (ring 0 kernel, ring 3 user);
- a **TSS descriptor** in the GDT tells the CPU which stack to switch to when
  an interrupt arrives (needed for the double-fault handler and user mode);
- `SYSCALL`/`SYSRET` (Milestone 0.8) derive their selectors from the GDT.

Limine enters the kernel with a GDT of its own, located in
*bootloader-reclaimable* memory. Once the physical memory manager reclaims
that memory, the table would be overwritten. So the kernel installs its own
GDT as early as possible.

### Layout

| Index | Selector | Segment | Descriptor (hex) |
|-------|----------|---------|------------------|
| 0 | `0x00` | Null (required) | `0000000000000000` |
| 1 | `0x08` | Kernel code, 64-bit, ring 0 | `00af9b000000ffff` |
| 2 | `0x10` | Kernel data, ring 0 | `00cf93000000ffff` |
| 3 | `0x1b` | User data, ring 3 | `00cff3000000ffff` |
| 4 | `0x23` | User code, 64-bit, ring 3 | `00affb000000ffff` |
| 5–6 | `0x28` | TSS (16-byte system descriptor) | built at boot from the TSS address |

A **selector** is the value loaded into a segment register: the table index
times 8, plus the *requested privilege level* (RPL) in the low two bits.
That's why user selectors end in `3`.

User data comes **before** user code on purpose. `SYSRET` computes the user
selectors as fixed offsets from one base value in the `STAR` MSR: user data
at +8, user code at +16. Choosing this order now means no selector ever has
to be renumbered.

### Descriptor encoding

Each descriptor is 8 bytes with its fields split up for 80286
compatibility (see `arch/x86_64/gdt_descriptor.h`). The parts that matter in
64-bit mode:

- **Access byte**: present, privilege level (0 or 3), code vs. data,
  readable/writable. The *accessed* bit is preset to 1, so the CPU never
  needs to write to the table when a segment is loaded.
- **Flags**: `L=1` marks a 64-bit code segment (`D` must then be 0). Data
  segments keep the conventional flat form (`G=1`, `D/B=1`), which 64-bit
  mode ignores.

`gdt_make_segment_descriptor()` is pure computation, and is unit-tested
against the well-known encodings above (`tests/unit/test_gdt_descriptor.c`).

### Loading it (`arch/x86_64/gdt_load.asm`)

`LGDT` only changes where the CPU *looks up* descriptors. Each segment
register keeps the descriptor cached when it was last loaded, so every
register must be reloaded:

1. `lgdt [rdi]` loads the table's address and size.
2. `DS`, `ES`, `FS`, `GS` and `SS` are loaded with the kernel data selector
   using `mov`.
3. `CS` cannot be written with `mov`. The routine pushes the new code
   selector and the address of the next instruction, then runs a 64-bit far
   return (`o64 retf`), which pops both and continues at that instruction
   with the new `CS`.

This runs with interrupts disabled. An interrupt arriving halfway through
would run with a mix of old and new segment state.

The table is in writable memory (`.bss`), not read-only data, because the CPU
writes a *busy* bit into the TSS descriptor when the task register is
loaded.

### Verification

At boot, `kmain()` reads every segment register back from the CPU (it doesn't
trust that the load worked) and prints:

```
[gdt] loaded: cs=0x08 ds=0x10 es=0x10 fs=0x10 gs=0x10 ss=0x10
```

If any value is wrong, the kernel panics (`[panic] KERNEL PANIC: ...`). The QEMU
boot test expects this exact line.

It was also checked once by hand with the QEMU monitor (`info registers`):

- `GDTR` base was `0xffffffff80003000`, which is the address of the `gdt`
  symbol in the kernel ELF. The limit was `0x27` (5 entries × 8 − 1) at
  the time; with the TSS slots added it is `0x37` (7 × 8 − 1).
- The cached `CS` descriptor was `00af9b…`, matching the unit-tested
  encoding.

### Known limitations

- **Boot CPU only.** Other CPU cores are not started yet. Each one will need
  the GDT loaded, and its own TSS.

## The TSS

### What it does in 64-bit mode

The *Task State Segment* was designed for hardware task switching, which
64-bit mode no longer supports. What remains is a table of **stack
pointers** the CPU loads automatically when an interrupt or exception
arrives:

| Field | Purpose | AUREON OS |
|-------|---------|-----------|
| `RSP0` | Kernel stack to switch to when an interrupt arrives while user code (ring 3) runs | 0, unused until user mode (Milestone 0.8) |
| `RSP1`, `RSP2` | The same for rings 1 and 2 | 0, never used |
| `IST1`–`IST7` | *Interrupt Stack Table*: stacks an IDT entry can name, which the CPU then **always** switches to | IST1–3 in use (below) |
| I/O map base | Offset of the I/O permission bitmap | `0x68` = TSS size, meaning *no bitmap* |

### Why the IST matters

Some exceptions can happen *because* the current stack is unusable. The
classic case is a **kernel stack overflow**:

1. The overflow touches an unmapped page → page fault.
2. The CPU tries to push the page-fault frame onto the same broken stack →
   fails → **double fault**.
3. Without an IST entry, the double-fault frame goes onto that stack too →
   fails again → **triple fault** → the machine resets, reporting nothing.

With the double-fault IDT entry pointing at IST1, step 3 instead switches to
a separate, known-good stack, and the handler can report what happened.

| IST | Used by | Why it needs its own stack |
|-----|---------|----------------------------|
| 1 | Double fault (`#DF`) | Often *caused* by a broken stack |
| 2 | Non-maskable interrupt (`NMI`) | Can arrive at any instruction, even halfway through a stack switch |
| 3 | Machine check (`#MC`) | Hardware error; the interrupted state cannot be trusted |

These three stop the kernel even if they came while a program ran: they
report a failure of the machine or the kernel, not of the program.

Each stack is 16 KiB. `tss_init()` runs before any memory allocator exists,
so it starts with stacks statically allocated in `.bss`. Once the kernel
has its own page tables, they are replaced by mapped stacks with guard
pages (see [VIRTUAL_MEMORY.md](../memory/VIRTUAL_MEMORY.md)). The IDT gates for
vectors 8, 2 and 18 select them (see below).

### Descriptor and loading

The TSS descriptor is a 16-byte *system descriptor*: the low 8 bytes use
the code/data layout with access byte `0x89` (present, ring 0, available
64-bit TSS) and byte granularity, and the high 8 bytes hold bits 32–63 of
the base address. `gdt_make_tss_descriptor()` builds it, and is
unit-tested against values worked out by hand from the bit layout.

`LTR 0x28` loads the task register. The CPU then checks that the
descriptor names an *available* TSS, and changes its type in the GDT to
*busy* (`0x89` → `0x8b`). That is why the GDT must be writable.

### Verification

The kernel doesn't trust that LTR worked. It checks two things only the CPU
could have caused, and panics if either is wrong:

- `STR` (read task register) returns `0x28`;
- the TSS descriptor in the GDT now has the *busy* type.

```
[tss] loaded: tr=0x28 type=busy
```

It was also checked once by hand with the QEMU monitor:

| Check | Expected | Observed |
|-------|----------|----------|
| TR base | address of the `tss` symbol | `0xffffffff8000f040` = `tss` |
| TR limit | 104 − 1 | `0x67` |
| IST1–3 (read from memory) | `ist_stacks` + 16, 32, 48 KiB | `…7040`, `…b040`, `…f040`, with `ist_stacks` at `…3040` |
| I/O map base | `0x68` | `0x0068` |

### Known limitations

- **Guard pages only after paging is set up.** The early `.bss` IST stacks
  have no guard pages, and the `ist_stacks` array sits directly after the
  GDT, so an overflow of the double-fault stack during early boot would
  silently corrupt the GDT. After the switch to the kernel's page tables,
  the guarded stacks replace them.
- **`RSP0` is 0.** Fine while only kernel code runs; it must be set before
  the first switch to user mode.
- **One TSS.** Each CPU core will need its own TSS and IST stacks once more
  cores are started.

## The IDT

### Gates

The *Interrupt Descriptor Table* has 256 entries, one per vector. Each is a
16-byte *gate* holding the handler address, the code segment selector, an
IST index, the gate type and the privilege level allowed to raise the
vector with `INT n`. `idt_make_gate()` (`arch/x86_64/idt_descriptor.h`)
builds one and is unit-tested (`tests/unit/test_idt_descriptor.c`).

`idt_init()` (`arch/x86_64/idt.c`) fills the 32 CPU exception vectors and
the 16 IRQ vectors `0x20`–`0x2f` (see [Hardware
interrupts](#hardware-interrupts)); the other 208 stay zero, which the CPU
treats as *not present*. Every gate is:

| Field | Value | Why |
|-------|-------|-----|
| Selector | `0x08` | Kernel code segment |
| Type | Interrupt gate | Clears `IF` on entry, so no maskable interrupt can run on top of a half-handled fault or interrupt |
| DPL | 0 | User code (later) cannot raise exceptions or IRQs with `INT n` |
| IST | 1 for `#DF`, 2 for `NMI`, 3 for `#MC`, 0 (no switch) otherwise | See [Why the IST matters](#why-the-ist-matters) |

The table lives in `.bss` (zeroed by Limine) and is loaded with `LIDT`
(limit `0x0fff` = 256 × 16 − 1).

### Entry stubs (`arch/x86_64/isr_stubs.asm`)

Each vector has its own small assembly stub. The CPU pushes an error code
for only some exceptions (8, 10–14, 17, 21, 29, 30), so stubs for the others,
and for the IRQs, push a placeholder 0 first; every stub then pushes its vector number. All of
them jump to `isr_common`, which:

1. pushes all 15 general-purpose registers;
2. passes the stack pointer, now pointing at a `struct interrupt_frame`
   (`arch/x86_64/interrupt_frame.h`), to `interrupt_dispatch()`, after `cld`
   because the C ABI requires the direction flag clear;
3. restores the registers from the frame, drops the vector and error code,
   and returns with `IRETQ`.

The frame is 22 × 8 = 176 bytes, a multiple of 16, so the stack stays
16-byte aligned for the C call (the CPU aligns `RSP` before pushing its own
part). Static assertions pin the field offsets to the push order.

### Exception handling (`arch/x86_64/exceptions.c`)

- **`#BP` (vector 3)** is counted and returns. `INT3` is a trap: the saved
  `RIP` already points past the instruction, so execution simply resumes.
- **Every other exception** is fatal for now. The handler prints a report
  and calls `panic()`:

  ```
  [exception] #PF Page Fault (vector 0x0e)
  [exception] error=0x0000000000000000 cr2=0x0000700000000000
  [exception] rip=... cs=0x0000000000000008 rflags=...
  [exception] rsp=... ss=0x0000000000000010
  [exception] rax=... rbx=... rcx=...
  ...
  [panic] KERNEL PANIC: unhandled CPU exception
  [panic] system halted
  ```

  The report names the exception (Intel SDM Vol. 3A, table 7-1), and gives
  the error code, the interrupted `RIP`, `CS`, `RFLAGS`, `RSP`, `SS` and all
  general-purpose registers. For a page fault it also gives `CR2`, the
  faulting address, read before anything else could fault and overwrite it.

`panic()` (`kernel/panic.c`) disables interrupts, prints the reason and halts
the CPU for good. A second panic while printing the first just halts.

### Verification

At boot, `kmain()` checks with `SIDT` that the CPU's IDTR holds the kernel
IDT's base and limit, then runs a self-test of the whole path:

```
[idt] loaded: 32 exception gates, 23 IRQ gates, limit=0x0fff
[idt] self-test: int3 handled, execution resumed, registers preserved
```

The self-test loads markers into `R8` and `R11`, runs `INT3`, and checks
that the breakpoint handler ran exactly once and that both registers came
back unchanged. Both are caller-saved, so the C handler is free to clobber
them: only the stub's save and restore can preserve them, and the two
different markers would also catch a restore that swapped them.

The fatal path is tested by causing real faults. Booting with
`selftest=<case>` on the kernel command line (`kernel/selftest.c`) makes the
kernel trigger one deliberately after the self-test:

| Case | Trigger | Exception |
|------|---------|-----------|
| `fault-de` | `div` by zero | `#DE`, vector 0x00 |
| `fault-ud` | `ud2` | `#UD`, vector 0x06 |
| `fault-gp` | read of non-canonical `0x0000800000000000` | `#GP`, vector 0x0d |
| `fault-pf` | read of unmapped `0x0000700000000000` | `#PF`, vector 0x0e |
| `fault-df` | `int3` with `RSP` pointing at unmapped memory | `#DF`, vector 0x08 |

The triggers are inline assembly, because dividing by zero or dereferencing
an invalid pointer in C is undefined behaviour the compiler may remove. The
double fault case tests the IST: the CPU cannot push the `#BP` frame, nor
the `#PF` frame that follows, and only the switch to the IST1 stack lets the
`#DF` be reported, with the unusable `rsp=0x0000700000000000` in the frame.
`make test-faults` boots each case in QEMU and checks the report (see
[TESTING.md](../TESTING.md)).

### Known limitations

- **Every exception except `#BP` panics.** Page faults are not recoverable
  yet; that needs processes and demand paging.

## Hardware interrupts

Devices signal the CPU with *interrupt requests* (IRQs). On QEMU's q35
machine, as on any PC, an IRQ from a legacy device takes this path:

```
PIT ──IRQ 0──▶ 8259 PIC ──INTR──▶ LAPIC LINT0 (ExtINT) ──▶ CPU ──▶ IDT vector 0x20
```

### The 8259 PICs (`arch/x86_64/pic.c`)

Two cascaded 8259 PICs take IRQ 0–7 (master) and 8–15 (slave, on the
master's IRQ 2). At reset the master delivers on vectors 0x08–0x0f, which
belong to CPU exceptions: IRQ 0 would look like a double fault. `pic_init()`
sends both chips the four initialization words, moving IRQ 0–15 to vectors
`0x20`–`0x2f`, and masks every line. Reading the two mask registers back
must give `0xffff`, or boot panics:

```
[pic] IRQ 0-15 remapped to vectors 0x20-0x2f, all masked
```

### The local APIC in virtual wire mode (`arch/x86_64/lapic.c`)

Every interrupt reaches the core through its local APIC. The master PIC's
output is wired to the LAPIC's `LINT0` pin, which UEFI firmware leaves
**masked**: with the PIC and the PIT correctly programmed, the first boot
of the timer code received no ticks at all. QEMU's monitor showed why: the
PIC had IRQ 0 pending (`irr=01`) and QEMU had counted 943 timer interrupts,
but `LVT0` read `0x00010700`, ExtINT with the mask bit set.

`lapic_init()` reads the LAPIC's physical base from the `IA32_APIC_BASE`
MSR, maps the register page uncached with `vmm_map_mmio()` (see
[VIRTUAL_MEMORY.md](../memory/VIRTUAL_MEMORY.md)), and sets *virtual wire mode*
(MultiProcessor Specification, 3.6.2.2):

| Register | Value | Meaning |
|----------|-------|---------|
| `LVT LINT0` | `0x700` | ExtINT, unmasked: the CPU takes the vector from the PIC |
| `LVT LINT1` | `0x400` | NMI, unmasked |
| `LVT Timer`, `LVT Error` | masked | The LAPIC's own sources stay off |
| `TPR` | 0 | Accept every priority |
| Spurious vector register | `0x1ff` | APIC software-enabled, spurious vector `0xff` |

Then it reads `LINT0`, `LINT1` and the enable bit back, and panics if the
LAPIC did not take them:

```
[lapic] registers at 0x00000000fee00000 mapped at 0xffffd800003ea000, virtual wire mode: LINT0 ExtINT, LINT1 NMI
```

### Dispatch (`arch/x86_64/irq.c`)

`interrupt_dispatch()` passes vectors `0x20`–`0x2f` to `irq_dispatch()`,
which:

1. **drops spurious interrupts.** If a line is deasserted before the CPU
   acknowledges it, the PIC reports its lowest-priority line (IRQ 7, or 15
   on the slave) without marking it in service. `pic_handle_spurious()`
   reads the in-service register to tell; a spurious interrupt is counted
   and not acknowledged, except that a spurious IRQ 15 still gets an end of
   interrupt on the master, which did see its cascade line;
2. **panics on an IRQ with no handler**, after reporting it. That is a bug:
   a line unmasked without a handler, or the vector raised in software;
3. **calls the handler**, which drivers install with `irq_register()`.
   Registering unmasks the line, and a second handler for the same line
   panics;
4. **sends the end of interrupt** to the PIC, to the slave too for IRQ
   8–15. Until it does, the PIC delivers nothing of the same or lower
   priority.

IRQs use interrupt gates without an IST, so a handler runs with interrupts
disabled, on the stack of the code it interrupted. Handlers must be short.

Lines in use:

| IRQ | Vector | Device | Driver |
|-----|--------|--------|--------|
| 0 | `0x20` | PIT channel 0 | `drivers/timer/pit.c`, see [TIMER.md](TIMER.md) |
| 1 | `0x21` | PS/2 keyboard | `drivers/input/keyboard.c`, see [KEYBOARD.md](KEYBOARD.md) |

Every other line stays masked.

### Verification

- **The whole path, with real interrupts.** Boot enables interrupts and
  waits for 10 timer ticks (see [TIMER.md](TIMER.md)). Each one goes
  through the PIT, the PIC, the LAPIC, the IDT gate, the stub and the
  dispatcher. Without the end of interrupt the PIC delivers only the first
  tick; removing it on purpose made the self-test panic.
- **A second device.** The boot test types a shell session on the virtual
  keyboard and checks the output, which needs IRQ 1 delivered and acknowledged
  once per byte while the timer keeps interrupting too.
- **The unhandled path.** The `irq-unhandled` self-test case raises vector
  `0x23` (IRQ 3, which has no handler) with `INT`, and must end in:

  ```
  [irq] unexpected IRQ 0x03 (vector 0x23) at rip=0x...
  [panic] KERNEL PANIC: unhandled IRQ
  ```

### Known limitations

- **ISA IRQs only.** After `acpi_init()`, `irq_use_ioapic()` routes the
  16 ISA IRQs through the I/O APIC (with the MADT's overrides: the PIT's
  IRQ 0 is on GSI 2 under QEMU), masks the PICs and LINT0, and ends
  interrupts at the LAPIC. The PICs stay the fallback: with no usable I/O
  APIC, or `ioapic=off` on the command line. PCI interrupt lines and MSI
  are not routed yet.
- The LAPIC's spurious vector `0xff` has a gate that only returns.
- **Nesting is not possible.** Interrupt gates keep `IF` clear for the
  whole handler.
