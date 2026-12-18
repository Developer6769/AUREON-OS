# Physical Memory

Milestone 0.3 gives the kernel a physical memory manager (PMM): something
that hands out 4 KiB pages of RAM and takes them back. This document covers
where the information about memory comes from, how the PMM tracks it, and
what is verified.

| Component | Status |
|-----------|--------|
| Memory map and HHDM from Limine | **Implemented** |
| Page bitmap | **Implemented and unit-tested** |
| Page allocator (`pmm_alloc_page` / `pmm_free_page`) | **Implemented and verified at boot** |
| Reclaiming bootloader memory | **Implemented** (after the switch to the kernel's own page tables and stack) |
| Multi-page (contiguous) allocations (`pmm_alloc_pages`) | **Implemented** |

## Where the information comes from

The kernel asks Limine for two things (requests in `kernel/main.c`):

- **The memory map**: a list of physical address ranges, sorted and
  non-overlapping, each with a type.
- **The HHDM offset**: Limine maps all physical memory into the higher half
  at one fixed offset, the *higher-half direct map*. Physical address `p` is
  reachable at virtual address `offset + p`. This is how the kernel reads
  and writes a page it only knows by physical address. In QEMU the offset is
  `0xffff800000000000`.

Both are required. If either is missing, or the map has no usable memory,
the kernel panics.

`mm/memmap.c` logs every region at boot:

```
[boot] HHDM offset 0xffff800000000000
[memmap] 0x0000000000000000-0x0000000000000fff 4 KiB bootloader-reclaimable
[memmap] 0x0000000000001000-0x000000000009ffff 636 KiB usable
[memmap] 0x0000000000100000-0x00000000007fffff 7168 KiB usable
...
[memmap] 31 regions, usable 213380 KiB
```

### Region types

| Type (log name) | Meaning | PMM |
|-----------------|---------|-----|
| `usable` | Free RAM | Freed, handed out |
| `bootloader-reclaimable` | Limine's page tables, its stack, the request responses | In use until reclaimed, then handed out; sets the end of the tracked range |
| `kernel-and-modules` | The loaded kernel image | Always in use |
| `acpi-reclaimable` | ACPI tables, free once parsed | Always in use (for now) |
| `acpi-nvs`, `reserved`, `reserved-mapped`, `bad-memory` | Must never be touched | Always in use |
| `framebuffer` | Video memory | Always in use |

The bitmap covers every page from 0 up to the end of the highest usable or
bootloader-reclaimable region, whatever its type. Pages that are never
freed simply stay marked used. Regions above that end (in QEMU, the
framebuffer and the PCI and firmware ranges above 2 GiB) are outside the
bitmap altogether.

Bootloader-reclaimable memory stays in use while the kernel still runs on
Limine's page tables and stack and reads its responses from there. Once the
kernel has switched to its own page tables and stack,
`pmm_reclaim_bootloader_memory()` frees it (42 MB in QEMU); the bitmap
already covers it, so nothing needs resizing. See
[VIRTUAL_MEMORY.md](VIRTUAL_MEMORY.md).

## The page bitmap (`mm/page_bitmap.c`)

One bit per 4 KiB page: 1 = in use, 0 = free. Page *n* is physical address
*n* × 4096. 256 MiB of RAM needs 65,536 bits = 8 KiB of bitmap.

- **Starts all used.** Only ranges explicitly freed can ever be allocated,
  so a mistake leaves memory unused rather than handing out memory that
  belongs to someone else. The padding bits after the last page in the last
  word are set too and stay set.
- **Allocation** returns the lowest free page. It scans whole 64-bit words,
  skipping full ones, starting from a *search hint*: an index below which no
  page is free. Freeing a lower page moves the hint back.
- **Freeing** a page that is already free, or out of range, returns `false`
  and changes nothing.
- **Range operations** clip to the tracked pages without integer overflow,
  and count only pages that actually change state, so the free count is
  always exact.

The bitmap has no hardware or bootloader dependency, so it runs as a host
unit test (`tests/unit/test_page_bitmap.c`) under AddressSanitizer and
UndefinedBehaviorSanitizer. The test was validated by breaking the code on
purpose: counting already-free pages again made 4 checks fail, starting with
all pages free made 237 fail.

## The allocator (`mm/pmm.c`)

`pmm_init()`:

1. Finds the end of the highest usable or bootloader-reclaimable region and
   sizes the bitmap to cover every page below it.
2. Places the bitmap at the start of the first usable region large enough
   for it (never page 0), and accesses it through the HHDM.
3. Marks every page used, then frees the whole pages inside each usable
   region. A partial page at the edge of a region stays used.
4. Reserves page 0 and the bitmap's own pages.

```
[pmm] tracking 65268 pages, bitmap 8 KiB at 0x0000000000001000, free 213372 KiB
```

The free total is the usable total minus the bitmap.

| Function | Behaviour |
|----------|-----------|
| `pmm_alloc_page()` | Physical address of a free page, now marked used; `PMM_NO_PAGE` (0) when none is left. Contents are not cleared |
| `pmm_free_page(p)` | Marks the page free. Panics if `p` is unaligned, page 0, past the tracked range, or already free |
| `pmm_reclaim_bootloader_memory(map)` | Frees every bootloader-reclaimable region; only once nothing uses that memory (see [VIRTUAL_MEMORY.md](VIRTUAL_MEMORY.md)) |
| `pmm_free_page_count()` | Pages currently free |
| `pmm_physical_to_virtual(p)` | `p` + HHDM offset |

Page 0 is never handed out, which lets 0 mean "no page", and keeps a null
physical address from ever looking valid.

### Verification

At boot, after `pmm_init()`, the kernel allocates two pages and checks that
they are distinct and page-aligned and that the free count dropped by two.
It fills each whole page with its own pattern through the HHDM, reads both
back, frees them, and checks the free count is restored:

```
[pmm] self-test: 2 pages allocated, written, verified and freed
```

The QEMU boot test expects this line and the tracking line. The
double-free check is tested separately: booting with
`selftest=pmm-double-free` frees a page twice, and `make test-faults`
expects the panic.

### Known limitations

- **No owner tracking.** The bitmap records only used or free, not why.
  Freeing a page that was reserved (firmware memory, the bitmap itself)
  instead of allocated is not detected.
- **Contiguous runs by linear search.** `pmm_alloc_pages` finds a run of
  free pages (for DMA rings and the desktop's buffers) by scanning; there is
  no buddy allocator, so a long run can fail in fragmented memory.
- **Linear search.** The hint keeps allocation fast while memory fills from
  the bottom, but a free page far above many full words still costs a scan.
- **One CPU only.** Each allocation and free runs with interrupts off, so
  threads cannot race on the bitmap; with more than one CPU it would need a
  spinlock.
