# Descriptor Tables and Interrupts

Milestone 0.2 sets up the CPU structures the kernel needs before it can
safely handle exceptions and interrupts. This document covers what is
implemented so far.

| Component | Status |
|-----------|--------|
| GDT (Global Descriptor Table) | **Implemented and verified** |
| TSS (Task State Segment) | Planned |
| IDT (Interrupt Descriptor Table) | Planned |
| CPU exception handlers | Planned |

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

If any value is wrong, the kernel prints a `FATAL` line and halts. The QEMU
boot test expects this exact line.

It was also checked once by hand with the QEMU monitor (`info registers`):

- `GDTR` base was `0xffffffff80003000`, which is the address of the `gdt`
  symbol in the kernel ELF; the limit was `0x27` (5 entries × 8 − 1).
- The cached `CS` descriptor was `00af9b…`, matching the unit-tested
  encoding.

### Known limitations

- **No TSS yet.** The task register still holds a stale selector (`0x38`)
  from Limine's table. Nothing uses it until the TSS is added.
- **Boot CPU only.** Other CPU cores are not started yet. Each one will need
  the GDT loaded, and its own TSS.
