# Kernel Heap

Milestone 0.5 gives the kernel `kmalloc()` and `kfree()`: memory of any
size, rather than whole pages.

| Component | Status |
|-----------|--------|
| Allocator core: blocks, merging, checks (`mm/heap.c`) | **Implemented and unit-tested** |
| Kernel heap: `kmalloc`, `kzalloc`, `kfree` (`mm/kheap.c`) | **Implemented and verified at boot** |
| Detecting double frees, bad pointers, corrupted headers | **Implemented and verified** |
| Locking | `kmalloc` and `kfree` run with interrupts off (one CPU); the pages under the heap come from `vmm_alloc_pages`, also interrupt-safe |

## Interface

```c
void *kmalloc(size_t size);  /* 16-byte aligned, contents undefined; NULL on 0 or out of memory */
void *kzalloc(size_t size);  /* the same, zeroed */
void kfree(void *pointer);   /* NULL is ignored; panics on anything else that is wrong */
```

The heap is set up right after the kernel's page tables, so everything from
then on can use it.

## Where the memory comes from

The heap grows in **chunks** from `vmm_alloc_pages()` (see
[VIRTUAL_MEMORY.md](VIRTUAL_MEMORY.md)): at least 64 KiB, or as much as one
large allocation needs. Every chunk has the VMM's unmapped guard page below
it. A chunk that becomes entirely free goes back to `vmm_free_pages()`,
except the last one, so freeing everything and allocating again does not
map and unmap pages every time.

## Layout

```
chunk:  [chunk header][block][block] ... [block][end marker]
block:  [header 16 B][payload ...]
free:   [header 16 B][next][prev] ... [size]   (links and footer)
```

- **Headers** are 16 bytes, so every payload is 16-byte aligned. A header
  holds the block size, a "used" flag, a "previous block used" flag and a
  **check value** computed from the header's own address and contents.
- **Free blocks** hold the free-list links in their payload and a copy of
  their size in their last 8 bytes (a footer), so the block after them can
  find their start. The smallest block is 48 bytes.
- **The end marker** is a used block of size 0, so merging stops at the end
  of a chunk; at the start, the first block always has "previous used" set.

**Allocation** takes the first block on a LIFO free list that is large
enough, splitting off the rest if it is at least 48 bytes. If none fits, the
heap grows by a chunk.

**Freeing** merges the block with a free neighbour on either side, so two
free blocks are never next to each other.

## Catching mistakes

`kfree()` validates before it changes anything, and panics on:

| Mistake | How it is detected | Panic |
|---------|--------------------|-------|
| Pointer not from the heap | misaligned, or not inside any chunk | `kfree: not a heap pointer` |
| Pointer into the middle of a block, or a header overwritten by an overflow | the check value does not match the header | `kfree: corrupted block header (heap overflow?)` |
| Double free | the header is valid but not "used" | `kfree: double free` |

A block merged into the free block before it keeps its own header,
rewritten as free, so freeing it a second time is still reported as a
double free.

`heap_check()` walks every chunk and the free list and checks all of the
above, footers, flags, that no two free blocks are adjacent, and that the
counters agree.

## Verification

`tests/unit/test_heap.c` (406 checks) covers alignment and block placement,
merging in all 6 orders of freeing three neighbours, every kind of bad
free, growth, chunk release, a failing grow callback, and sizes that would
overflow. A 20000-step random run with up to 128 live blocks fills every
allocation with a pattern and verifies it before freeing, with
`heap_check()` after every step.

Four deliberate bugs were caught: no merge with the next block, the next
block's "previous used" flag not updated, chunks never released, and a
merged-away header left marked "used". The last one first went unnoticed,
because the tests only freed blocks in the opposite order; the test for
that order was then added.

At boot, `kheap_self_test()` allocates 24, 100, 4000 and 100000 bytes (the
last needs a second chunk), checks alignment, placement and contents, frees
them out of order with `heap_check()` after each, checks the second chunk
went back and the heap is empty, and that `kzalloc()` zeroes the reused
block:

```
[heap] self-test: blocks of 24 to 100000 bytes written, checked and freed, large chunk returned, 64 KiB kept
```

Self-test cases for `make test-faults`:

| Case | Action | Expected |
|------|--------|----------|
| `heap-double-free` | free a block twice | `kfree: double free` |
| `heap-bad-free` | free a stack address | `kfree: not a heap pointer` |
| `heap-overflow` | write 40 bytes into a 32-byte block, then free the next block | `kfree: corrupted block header (heap overflow?)` |

## Known limitations

- **Free-list links are not protected.** An overflow into a *free* block's
  links is not detected and can crash a later allocation.
- **First fit over one list.** Allocation is linear in the number of free
  blocks. Size classes would make it faster when there are many.
- **No locking.** Needed once there are several CPUs or interrupt handlers
  that allocate.
- **No `krealloc` and no aligned allocation beyond 16 bytes.**
