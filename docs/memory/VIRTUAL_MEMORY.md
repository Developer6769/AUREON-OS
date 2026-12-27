# Virtual Memory

Milestone 0.4 makes the kernel run on page tables it built itself, instead
of the ones Limine left behind. With that, the kernel controls every
mapping and its permissions, gets a stack with a guard page, and can free
all the memory the bootloader used.

| Component | Status |
|-----------|--------|
| Page table entry encoding (`arch/x86_64/paging.h`) | **Implemented and unit-tested** |
| Page table mapper: map, unmap, translate (`mm/page_table.c`) | **Implemented and unit-tested** |
| Kernel page tables, W^X (`mm/vmm.c`) | **Implemented and verified at boot** |
| Guarded kernel stack | **Implemented and verified** |
| Guarded IST (exception) stacks | **Implemented and verified** |
| Kernel address range allocator, guarded page allocations | **Implemented, unit-tested and verified at boot** |
| Reclaiming bootloader memory | **Implemented** |
| Freeing empty page tables after unmap | Planned |
| User address spaces (`vmm_space_create`, one per program) | **Implemented and verified** (boot test) |
| Framebuffer mapping | **Implemented**, uncached (through `vmm_map_mmio`) |
| Write-combining framebuffer (PAT) | Planned |

## Paging on x86_64

A virtual address is translated through four tables of 512 eight-byte
entries: PML4 → PDPT → page directory → page table → 4 KiB page. Bits 47–39
of the address index the PML4, 38–30 the PDPT, 29–21 the page directory,
20–12 the page table, and 11–0 are the offset in the page. Bits 63–48 must
equal bit 47 (*canonical* addresses), which splits the address space into a
lower half and a higher half. CR3 holds the physical address of the PML4.

Each entry holds a physical address in bits 51–12 and flags in the rest:

| Flag | Bit | Meaning |
|------|-----|---------|
| Present | 0 | The entry is valid |
| Writable | 1 | Writes allowed (enforced for the kernel because CR0.WP is set) |
| User | 2 | Ring 3 may access |
| Huge | 7 | In a PDPT or PD entry: a 1 GiB or 2 MiB page, the walk stops |
| No-execute | 63 | Instruction fetches fault (needs EFER.NXE) |

The permissions of all levels combine, so the tables on the way are always
writable and executable, and the final entry alone decides. These
definitions are in `arch/x86_64/paging.h`, unit-tested in
`tests/unit/test_paging.c`.

## The mapper (`mm/page_table.c`)

`page_table_map()`, `page_table_unmap()` and `page_table_translate()` walk
and edit 4-level tables. They never touch CR3 or the TLB, and they reach
table memory through two callbacks (allocate a table, physical to virtual),
so the same code runs in the kernel and in host unit tests.

- Missing tables are allocated and zeroed (the allocator may return dirty
  pages). A user mapping makes the tables above it user-accessible.
- Unaligned or non-canonical addresses, physical addresses beyond 52 bits,
  mapping a page twice and unmapping an unmapped page are refused, with a
  result code, without allocating anything.
- Only 4 KiB pages are created. Translation understands 2 MiB and 1 GiB
  pages, whose bit 12 is the PAT bit rather than part of the address; map
  and unmap refuse to split them.
- If table memory runs out halfway, the tables already added stay (empty)
  and are reused by the next attempt.

`tests/unit/test_page_table.c` runs it against simulated physical memory
that starts at 0x40000000, so treating a physical address as a pointer (or
the reverse) goes outside the buffer and stops the test under
AddressSanitizer. It was validated by breaking the code on purpose: not
zeroing new tables (539 checks failed), keeping the PAT bit in huge page
translations (1 failed), and not propagating the user bit (1 failed).

## The kernel's page tables (`mm/vmm.c`)

`vmm_init()` builds a new PML4 from PMM pages and maps two things.

**The kernel image**, at the address it was linked for, using the section
boundaries exported by `arch/x86_64/linker.ld` and the physical load
address from Limine's *executable address* response:

| Range | Permissions |
|-------|-------------|
| Limine requests (first page) | read, write, no-execute |
| `.text` | read, execute |
| `.rodata` | read, no-execute |
| `.data`, `.bss` | read, write, no-execute |

No page is both writable and executable (W^X).

**The higher-half direct map (HHDM)**, at the same offset Limine used, so
every pointer the kernel already holds stays valid. It covers the region
types Limine maps there (usable, bootloader-reclaimable, ACPI, reserved
mapped, the kernel image), all no-execute. The kernel image's alias in the
HHDM is read-only, so the kernel's code cannot be modified through it. The
framebuffer is left out until the kernel programs a write-combining memory
type for it (PAT). Nothing is mapped in the lower half.

No-execute is used only if Limine enabled EFER.NXE (the CPU supports it);
otherwise the bit would be reserved and every mapping using it would fault.

### Switching safely

Loading a new CR3 changes what every address means, including the stack
the kernel is running on. Before the switch, `vmm_init()` translates every
page of the kernel image, the current stack, kernel code and data, and the
memory map response in both the old (Limine's) and the new tables, and
panics unless each reaches the same physical page. Leaving the data segment
out on purpose made this check stop the boot before the switch, naming the
address.

```
[vmm] switched to kernel page tables, cr3=0x0000000000003000
[vmm] kernel image 88 KiB mapped W^X, HHDM 65312 pages, 134 page tables, NX on
```

### Kernel stacks

Kernel stacks live in a stack area at `0xffffe00000000000`, split into
fixed 128 KiB slots. `vmm_map_stack(slot, pages)` maps fresh, zeroed pages
starting one page into the slot and leaves that first page unmapped as a
**guard page**, checking it really is unmapped. The rest of the slot is
unmapped too.

| Slot | Stack | Range | Guard page |
|------|-------|-------|------------|
| 0 | Boot CPU kernel stack, 64 KiB | `0xffffe00000001000`–`0xffffe00000011000` | `0xffffe00000000000` |
| 1 | IST1, double fault, 16 KiB | `0xffffe00000021000`–`0xffffe00000025000` | `0xffffe00000020000` |
| 2 | IST2, NMI, 16 KiB | `0xffffe00000041000`–`0xffffe00000045000` | `0xffffe00000040000` |
| 3 | IST3, machine check, 16 KiB | `0xffffe00000061000`–`0xffffe00000065000` | `0xffffe00000060000` |

### The kernel stack

Limine's stack is in bootloader-reclaimable memory, so the kernel maps its
own in slot 0. `kmain()` then moves
onto it with `cpu_switch_stack()` and finishes boot in
`kmain_on_kernel_stack()`, which first checks RSP is really inside it.

A stack overflow now runs into the guard page instead of silently
overwriting whatever lies below. The resulting page fault cannot be
delivered on the overflowing stack either, so the CPU raises a double
fault, which runs on its own IST1 stack and is reported:

```
[exception] #DF Double Fault (vector 0x08)
[exception] rsp=0xffffe00000001000 ss=0x0000000000000010
```

### The IST stacks

The double fault, NMI and machine check handlers run on their own stacks,
named in the TSS (see [INTERRUPTS.md](../hardware/INTERRUPTS.md)). `tss_init()` runs
before any allocator exists, so it starts with stacks in `.bss`, which have
no guard pages: an overflow would silently corrupt the data next to them.
Right after the switch to the kernel's page tables, the kernel maps a
guarded 16 KiB stack for each in slots 1–3 and points the TSS at them with
`tss_set_ist_stack()`, reading each value back. The CPU reads the TSS on
every exception that uses an IST slot, so this takes effect at once.

```
[tss] IST stacks moved to guarded mappings: 0xffffe00000025000 0xffffe00000045000 0xffffe00000065000
```

The `.bss` stacks remain in use only for exceptions before paging is set
up.

### Allocating kernel memory

Code that needs memory mapped somewhere in the kernel, such as the heap
(see [HEAP.md](HEAP.md)), uses `vmm_alloc_pages(pages)` and `vmm_free_pages(address, pages)`.
Allocations come from a 64 GiB area at `0xffffd00000000000`:

```
 ...| guard | pages ... | guard | pages ... |   free   ...
```

- **Address ranges** come from `mm/va_range.c`: a sorted array of free
  ranges in static storage (256 entries, one per separate hole), first fit
  from the lowest address, merging with both neighbours on free. Double
  frees, ranges overlapping free space or outside the area, and a free that
  would need an entry when none is left are refused.
- **Every allocation reserves one extra page in front** and leaves it
  unmapped as a guard page; the pages above it are fresh PMM pages, zeroed,
  mapped writable and no-execute. If physical memory runs out partway,
  everything taken so far is given back.
- **Freeing validates first.** Allocations sit back to back and free space
  is unmapped, so a live allocation is exactly an unmapped page, the given
  number of mapped pages, and an unmapped page after them. A wrong address
  or page count fails that check and panics before anything changes.

`tests/unit/test_va_range.c` checks the free list's invariants (sorted,
inside the area, never touching, summing to the free total) after every
operation, 1017 checks. Three deliberate bugs were each caught: no overlap
check, no merge with the following range, and no capacity check (which
AddressSanitizer stopped as a buffer overflow).

```
[vmm] allocator self-test: 3 pages at 0xffffd00000001000 zeroed, guarded, written, freed and reused
```

### Mapping device registers

Devices such as the local APIC expose their registers as physical memory
outside RAM, which the HHDM does not cover. `vmm_map_mmio(physical, pages)`
maps them in a separate 64 GiB area at `0xffffd80000000000`, each mapping
above an unmapped guard page, like allocations:

- **Uncached.** The pages are mapped with `PCD` and `PWT`, which the
  power-on PAT turns into *uncacheable*: every read and write reaches the
  device, in program order. Writable and no-execute.
- **A separate area.** Device memory must never reach the PMM, so it is not
  in the allocation area, where `vmm_free_pages()` would accept it.
- **Permanent.** No driver unmaps its registers yet, so the area is a bump
  allocator.
- **Not for RAM.** Mapping RAM uncached while the HHDM maps it cached would
  give one page two memory types, which the CPU does not support. The caller
  must pass device memory.

The first user is the framebuffer (see [FRAMEBUFFER.md](../hardware/FRAMEBUFFER.md)),
whose 1000 pages at 1280x800 start at `0xffffd80000001000`. The local APIC
(see [INTERRUPTS.md](../hardware/INTERRUPTS.md)) comes next, above another guard page,
at `0xffffd800003ea000`.

### Reclaiming the bootloader's memory

After the switch, nothing uses bootloader-reclaimable memory any more: the
kernel runs on its own page tables and stack, its GDT, IDT and TSS are in
`.bss`, and it keeps its own copy of the command line.
`pmm_reclaim_bootloader_memory()` copies the reclaimable ranges out of the
memory map (which lives in that memory too) and frees them. No Limine
response may be read after that.

```
[pmm] reclaimed 42352 KiB of bootloader memory from 8 regions, free 255052 KiB
```

The figure was checked against the same boot's memory map: the 8
bootloader-reclaimable regions sum to 42,356 KiB, minus page 0, which is
never handed out.

## Program memory from `mmap` (`kernel/process/process.c`)

`mmap(length)` reserves up to 64 MiB of zeroed memory and returns its
address: region `n` (0 to 15) always starts at `0x100000000000 + n * 64
MiB`, so a region given back and asked for again reuses its page tables.
Nothing is mapped then. A program's first touch of a page in one of its
regions is a not-present page fault from ring 3; the fault handler asks
`process_demand_page()`, which maps a zeroed page and returns to the
instruction. A system call about to touch such a page (`user_range()` in
`kernel/process/usercopy.c`) maps it the same way first, so the kernel itself never
faults on program memory. A program has at most 32 MiB of pages present
(`PROCESS_RESIDENT_MAX`), those of its image and stack included; past that, or with no free page left,
the fault is not satisfied and the program ends with status 139, never the
kernel.

`munmap(address, length)` takes a whole region back (`length` as given to
`mmap`): each present page is unmapped (`vmm_space_unmap_free()`, with
`invlpg`) and freed. A program's exit frees whatever is left with the rest
of its address space. `memtest` checks it all: 20 rounds of 8 MiB, every
page zero at first and keeping what was written, a system call into an
untouched page, the 16-region limit, and MemFree the same before and
after; `memtest after` and `memtest limit` must fault.

## Verification

At boot, `vmm_self_test()` checks that CR3 holds the kernel's PML4, that
text, rodata, data and the request page have the intended writable and
no-execute bits, and that a page mapped at an unused address
(`0xffffc00000000000`) can be written there, read back through the HHDM,
and unmapped again. It then allocates 3 pages with `vmm_alloc_pages()`,
checks they are zeroed and writable with unmapped pages on both sides,
frees them, checks the physical page count (apart from page tables created
for the area, which stay) and the address space are restored, and that the
next allocation reuses the range. Allocating without the guard page made
the boot panic.

Self-test cases run by `make test-faults` show that the CPU, not just the
table bits, enforces the protections:

| Case | Action | Expected |
|------|--------|----------|
| `vmm-write-text` | write to the first byte of `.text` | `#PF`, error `0x3` (present, write), `cr2=0xffffffff80001000` |
| `vmm-exec-data` | call the first byte of `.data` | `#PF`, error `0x11` (present, instruction fetch) |
| `kernel-stack-overflow` | push until the guard page | `#DF` on IST1, `rsp=0xffffe00000001000` |
| `ist-stack-overflow` | on the IST1 stack, 64 bytes above its bottom, push until its guard page | `#DF` on a fresh IST1 stack (the CPU always reloads it from the top), `rsp=0xffffe00000021000` |
| `vmm-alloc-guard` | write 8 bytes below a 1-page allocation (after the heap's chunk, at `0xffffd00000012000`) | `#PF`, error `0x2` (not present, write), `cr2=0xffffd00000011ff8` |
| `vmm-bad-free` | free a 2-page allocation as 1 page | panic: `vmm_free_pages: not an allocation from vmm_alloc_pages` |

With text mapped writable and data executable on purpose, the first two
cases fail. With the guard page under the IST1 stack mapped on purpose, the
overflow ran one page further (`rsp=0xffffe00000020000`) and
`ist-stack-overflow` failed.

## Known limitations

- **4 KiB pages only.** The HHDM of 256 MiB takes 134 page-table pages;
  2 MiB pages would need far fewer. Fine at this size, worth revisiting
  for large machines.
- **Page tables are never freed.** Unmapping clears the entry but leaves
  an empty table in place (a program's go with its address space).
- **Shared regions** carry `PTE_SHARED` (bit 9) in each page: destroying or
  unmapping an address space leaves those pages alone, and the region's
  reference count frees them (`kernel/process/process.c`).
- **`mmap` is anonymous and whole-region only.** No files, no partial
  `munmap`, no protections other than read/write and no-execute, no
  copy-on-write (there is no `fork`).
- **One address space, one CPU.** There is no TLB shootdown, because there
  are no other CPUs yet.
- **Stacks still use fixed slots.** The kernel and IST stacks, and the
  first self-test page, are at fixed addresses rather than from
  `vmm_alloc_pages()`; new users of kernel memory should use the allocator.
- **Unguarded early IST stacks.** Until the switch to the kernel's page
  tables, the IST stacks are still the `.bss` ones without guard pages.
