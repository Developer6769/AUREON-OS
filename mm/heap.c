/*
 * mm/heap.c - General-purpose memory allocator. See heap.h.
 */
#include "mm/heap.h"

#define FLAG_USED      0x1u
#define FLAG_PREV_USED 0x2u
#define FLAG_MASK      0xfull

#define HEADER_SIZE 16u
/* Header, two free-list links and a footer, rounded up to the alignment. */
#define MIN_BLOCK_SIZE 48u
#define CHECK_MAGIC    0x4155524548454150ull /* "AUREHEAP" */
#define FREED          0xdfdfdfdfdfdfdfdfull /* no valid address, so using one faults */

struct heap_chunk {
    struct heap_chunk *next;
    size_t bytes;
};

struct heap_block {
    uint64_t size_flags;
    uint64_t check;
    /* Only in free blocks, in what would be the payload: */
    struct heap_block *next_free;
    struct heap_block *prev_free;
};

_Static_assert(sizeof(struct heap_chunk) == HEADER_SIZE, "chunk header size");
_Static_assert(sizeof(struct heap_block) == 32, "block layout");

static uint64_t block_size(const struct heap_block *block)
{
    return block->size_flags & ~FLAG_MASK;
}

static bool block_used(const struct heap_block *block)
{
    return (block->size_flags & FLAG_USED) != 0;
}

static bool prev_used(const struct heap_block *block)
{
    return (block->size_flags & FLAG_PREV_USED) != 0;
}

static uint64_t check_value(const struct heap_block *block, uint64_t size_flags)
{
    return CHECK_MAGIC ^ (uint64_t)(uintptr_t)block ^ (size_flags * 0x9e3779b97f4a7c15ull);
}

static bool header_valid(const struct heap_block *block)
{
    return block->check == check_value(block, block->size_flags);
}

static void set_header(struct heap_block *block, uint64_t size, uint64_t flags)
{
    block->size_flags = size | flags;
    block->check = check_value(block, block->size_flags);
}

static struct heap_block *block_at(uintptr_t address)
{
    return (struct heap_block *)address;
}

static struct heap_block *next_block(const struct heap_block *block)
{
    return block_at((uintptr_t)block + block_size(block));
}

static uint64_t *footer(const struct heap_block *block)
{
    return (uint64_t *)((uintptr_t)block + block_size(block) - sizeof(uint64_t));
}

static void set_prev_used(struct heap_block *block, bool used)
{
    const uint64_t flags =
        (block->size_flags & FLAG_MASK & ~(uint64_t)FLAG_PREV_USED) | (used ? FLAG_PREV_USED : 0u);
    set_header(block, block_size(block), flags);
}

static uintptr_t first_block_address(const struct heap_chunk *chunk)
{
    return (uintptr_t)chunk + HEADER_SIZE;
}

static uintptr_t end_marker_address(const struct heap_chunk *chunk)
{
    return (uintptr_t)chunk + chunk->bytes - HEADER_SIZE;
}

static void free_list_insert(struct heap *heap, struct heap_block *block)
{
    block->prev_free = NULL;
    block->next_free = heap->free_list;
    if (heap->free_list != NULL) {
        heap->free_list->prev_free = block;
    }
    heap->free_list = block;
}

static void free_list_remove(struct heap *heap, struct heap_block *block)
{
    if (block->prev_free != NULL) {
        block->prev_free->next_free = block->next_free;
    } else {
        heap->free_list = block->next_free;
    }
    if (block->next_free != NULL) {
        block->next_free->prev_free = block->prev_free;
    }
}

/* Mark `block` free with `size` and flags, write its footer, list it. */
static void make_free(struct heap *heap, struct heap_block *block, uint64_t size,
                      bool previous_used)
{
    set_header(block, size, previous_used ? FLAG_PREV_USED : 0u);
    *footer(block) = size;
    free_list_insert(heap, block);
}

void heap_init(struct heap *heap, heap_grow_fn grow, heap_release_fn release, void *context,
               size_t min_chunk_pages)
{
    *heap = (struct heap){
        .grow = grow,
        .release = release,
        .context = context,
        .min_chunk_pages = min_chunk_pages == 0 ? 1 : min_chunk_pages,
    };
}

/* Add a chunk large enough for a block of `need` bytes. */
static bool grow_heap(struct heap *heap, uint64_t need)
{
    if (heap->grow == NULL) {
        return false;
    }
    const uint64_t overhead = 2u * HEADER_SIZE; /* chunk header and end marker */
    const uint64_t pages_needed = (need + overhead + HEAP_PAGE_SIZE - 1) / HEAP_PAGE_SIZE;
    const size_t pages =
        pages_needed > heap->min_chunk_pages ? (size_t)pages_needed : heap->min_chunk_pages;
    struct heap_chunk *chunk = heap->grow(pages, heap->context);
    if (chunk == NULL) {
        return false;
    }
    chunk->bytes = pages * HEAP_PAGE_SIZE;
    chunk->next = heap->chunks;
    heap->chunks = chunk;
    heap->chunk_count++;
    heap->chunk_bytes += chunk->bytes;

    struct heap_block *block = block_at(first_block_address(chunk));
    make_free(heap, block, chunk->bytes - overhead, true);
    set_header(block_at(end_marker_address(chunk)), 0, FLAG_USED);
    return true;
}

static struct heap_block *find_fit(const struct heap *heap, uint64_t need)
{
    for (struct heap_block *block = heap->free_list; block != NULL; block = block->next_free) {
        if (block_size(block) >= need) {
            return block;
        }
    }
    return NULL;
}

void *heap_alloc(struct heap *heap, size_t size)
{
    if (size == 0 || size > SIZE_MAX / 2) {
        return NULL;
    }
    uint64_t need =
        ((uint64_t)size + HEAP_ALIGNMENT - 1) / HEAP_ALIGNMENT * HEAP_ALIGNMENT + HEADER_SIZE;
    if (need < MIN_BLOCK_SIZE) {
        need = MIN_BLOCK_SIZE;
    }

    struct heap_block *block = find_fit(heap, need);
    if (block == NULL) {
        if (!grow_heap(heap, need)) {
            return NULL;
        }
        block = heap->free_list; /* the new chunk's block, just inserted */
    }
    free_list_remove(heap, block);

    const uint64_t size_found = block_size(block);
    const uint64_t prev_flag = block->size_flags & FLAG_PREV_USED;
    if (size_found - need >= MIN_BLOCK_SIZE) {
        set_header(block, need, FLAG_USED | prev_flag);
        /* The block after the remainder already has "previous used" clear. */
        make_free(heap, next_block(block), size_found - need, true);
    } else {
        set_header(block, size_found, FLAG_USED | prev_flag);
        set_prev_used(next_block(block), true);
    }
    heap->used_bytes += block_size(block);
    heap->allocation_count++;
    return (void *)((uintptr_t)block + HEADER_SIZE);
}

static struct heap_chunk *chunk_containing(const struct heap *heap, uintptr_t address)
{
    for (struct heap_chunk *chunk = heap->chunks; chunk != NULL; chunk = chunk->next) {
        if (address >= first_block_address(chunk) && address < end_marker_address(chunk)) {
            return chunk;
        }
    }
    return NULL;
}

static void release_chunk(struct heap *heap, struct heap_chunk *chunk)
{
    struct heap_chunk **link = &heap->chunks;
    while (*link != chunk) {
        link = &(*link)->next;
    }
    *link = chunk->next;
    heap->chunk_count--;
    heap->chunk_bytes -= chunk->bytes;
    heap->release(chunk, chunk->bytes / HEAP_PAGE_SIZE, heap->context);
}

enum heap_result heap_free(struct heap *heap, void *pointer)
{
    if (pointer == NULL) {
        return HEAP_OK;
    }
    const uintptr_t address = (uintptr_t)pointer;
    if (address % HEAP_ALIGNMENT != 0) {
        return HEAP_NOT_A_HEAP_POINTER;
    }
    struct heap_chunk *chunk = chunk_containing(heap, address - HEADER_SIZE);
    if (chunk == NULL) {
        return HEAP_NOT_A_HEAP_POINTER;
    }
    struct heap_block *block = block_at(address - HEADER_SIZE);
    if (!header_valid(block)) {
        return HEAP_CORRUPT_HEADER;
    }
    const uint64_t size = block_size(block);
    if (size < MIN_BLOCK_SIZE || (uintptr_t)block + size > end_marker_address(chunk)) {
        return HEAP_CORRUPT_HEADER;
    }
    if (!block_used(block)) {
        return HEAP_DOUBLE_FREE;
    }
    struct heap_block *next = next_block(block);
    if (!header_valid(next)) {
        return HEAP_CORRUPT_HEADER;
    }
    struct heap_block *previous = NULL;
    if (!prev_used(block)) {
        const uint64_t previous_size = *(const uint64_t *)(address - HEADER_SIZE - 8);
        if (previous_size < MIN_BLOCK_SIZE || previous_size % HEAP_ALIGNMENT != 0 ||
            previous_size > (uintptr_t)block - first_block_address(chunk)) {
            return HEAP_CORRUPT_HEADER;
        }
        previous = block_at((uintptr_t)block - previous_size);
        if (!header_valid(previous) || block_used(previous)) {
            return HEAP_CORRUPT_HEADER;
        }
    }

    /* Validated: from here on, nothing fails. */
    heap->used_bytes -= size;
    heap->allocation_count--;
    /* Clear "used" in this header even if it is merged away below, so that
     * freeing the same pointer again is reported as a double free. */
    set_header(block, size, block->size_flags & FLAG_PREV_USED);

    struct heap_block *start = block;
    uint64_t merged = size;
    bool previous_flag = prev_used(block);
    if (!block_used(next)) {
        free_list_remove(heap, next);
        merged += block_size(next);
    }
    if (previous != NULL) {
        free_list_remove(heap, previous);
        merged += block_size(previous);
        start = previous;
        previous_flag = prev_used(previous);
    }
    const bool whole_chunk = heap->release != NULL && heap->chunk_count > 1 &&
                             (uintptr_t)start == first_block_address(chunk) &&
                             (uintptr_t)start + merged == end_marker_address(chunk);
    if (!whole_chunk) { /* one that goes back is no longer mapped */
        uint64_t *payload = pointer;
        for (uint64_t i = 0; i < (size - HEADER_SIZE) / sizeof *payload; i++) {
            payload[i] = FREED;
        }
    }
    make_free(heap, start, merged, previous_flag);
    set_prev_used(next_block(start), false);

    if (whole_chunk) {
        free_list_remove(heap, start);
        release_chunk(heap, chunk);
    }
    return HEAP_OK;
}

static bool check_chunk(const struct heap_chunk *chunk, size_t *free_blocks, size_t *used_bytes,
                        size_t *allocations)
{
    if ((uintptr_t)chunk % HEAP_PAGE_SIZE != 0 || chunk->bytes % HEAP_PAGE_SIZE != 0 ||
        chunk->bytes == 0) {
        return false;
    }
    const uintptr_t end = end_marker_address(chunk);
    bool previous_was_used = true;
    uintptr_t address = first_block_address(chunk);
    while (address < end) {
        const struct heap_block *block = block_at(address);
        const uint64_t size = block_size(block);
        if (!header_valid(block) || size < MIN_BLOCK_SIZE || size % HEAP_ALIGNMENT != 0 ||
            size > end - address || prev_used(block) != previous_was_used) {
            return false;
        }
        if (block_used(block)) {
            *used_bytes += size;
            (*allocations)++;
        } else {
            if (!previous_was_used || *footer(block) != size) {
                return false; /* two free blocks in a row, or a bad footer */
            }
            (*free_blocks)++;
        }
        previous_was_used = block_used(block);
        address += size;
    }
    const struct heap_block *marker = block_at(end);
    return address == end && header_valid(marker) && block_size(marker) == 0 &&
           block_used(marker) && prev_used(marker) == previous_was_used;
}

bool heap_check(const struct heap *heap)
{
    size_t free_blocks = 0;
    size_t used_bytes = 0;
    size_t allocations = 0;
    size_t chunks = 0;
    size_t chunk_bytes = 0;
    for (const struct heap_chunk *chunk = heap->chunks; chunk != NULL; chunk = chunk->next) {
        if (!check_chunk(chunk, &free_blocks, &used_bytes, &allocations)) {
            return false;
        }
        chunks++;
        chunk_bytes += chunk->bytes;
    }
    size_t listed = 0;
    const struct heap_block *previous = NULL;
    for (const struct heap_block *block = heap->free_list; block != NULL;
         block = block->next_free) {
        if (block_used(block) || block->prev_free != previous ||
            chunk_containing(heap, (uintptr_t)block) == NULL || ++listed > free_blocks) {
            return false;
        }
        previous = block;
    }
    return listed == free_blocks && used_bytes == heap->used_bytes &&
           allocations == heap->allocation_count && chunks == heap->chunk_count &&
           chunk_bytes == heap->chunk_bytes;
}

const char *heap_result_name(enum heap_result result)
{
    switch (result) {
    case HEAP_OK:
        return "ok";
    case HEAP_NOT_A_HEAP_POINTER:
        return "not a heap pointer";
    case HEAP_CORRUPT_HEADER:
        return "corrupted block header";
    case HEAP_DOUBLE_FREE:
        return "double free";
    }
    return "unknown result";
}
