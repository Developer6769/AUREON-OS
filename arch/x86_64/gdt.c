/*
 * arch/x86_64/gdt.c - The kernel's Global Descriptor Table. See gdt.h.
 */
#include "arch/x86_64/gdt.h"

#include "arch/x86_64/gdt_descriptor.h"

#include <stdint.h>

enum gdt_index {
    GDT_INDEX_NULL = 0,
    GDT_INDEX_KERNEL_CODE,
    GDT_INDEX_KERNEL_DATA,
    GDT_INDEX_USER_DATA,
    GDT_INDEX_USER_CODE,
    GDT_ENTRY_COUNT
};

#define GDT_SELECTOR_INDEX_SHIFT 3 /* selector = index << 3 | TI | RPL */
#define GDT_SELECTOR_RPL_MASK    0x3

/* The selector constants in gdt.h must match the table layout above. */
#define SELECTOR_MATCHES_INDEX(selector, index)                                                    \
    (((selector) & ~GDT_SELECTOR_RPL_MASK) == ((index) << GDT_SELECTOR_INDEX_SHIFT))
_Static_assert(SELECTOR_MATCHES_INDEX(GDT_KERNEL_CODE_SELECTOR, GDT_INDEX_KERNEL_CODE),
               "kernel code selector does not match its GDT index");
_Static_assert(SELECTOR_MATCHES_INDEX(GDT_KERNEL_DATA_SELECTOR, GDT_INDEX_KERNEL_DATA),
               "kernel data selector does not match its GDT index");
_Static_assert(SELECTOR_MATCHES_INDEX(GDT_USER_DATA_SELECTOR, GDT_INDEX_USER_DATA),
               "user data selector does not match its GDT index");
_Static_assert(SELECTOR_MATCHES_INDEX(GDT_USER_CODE_SELECTOR, GDT_INDEX_USER_CODE),
               "user code selector does not match its GDT index");

/* The operand of LGDT: table size minus one, then its linear address. */
struct gdt_pointer {
    uint16_t limit;
    uint64_t base;
} __attribute__((packed));

_Static_assert(sizeof(struct gdt_pointer) == 10, "LGDT operand must be 10 bytes");

/* Implemented in gdt_load.asm. */
void gdt_load(const struct gdt_pointer *pointer, uint16_t code_selector, uint16_t data_selector);

/*
 * The table lives in writable .data, not .rodata: the CPU sets the "busy" bit
 * in a TSS descriptor when the task register is loaded, so a read-only GDT
 * would page-fault once a TSS is added. The accessed bit is preset in every
 * code/data descriptor so the CPU never needs to write to those entries.
 */
static uint64_t gdt[GDT_ENTRY_COUNT] __attribute__((aligned(16)));

#define CODE_DATA_ACCESS (GDT_ACCESS_PRESENT | GDT_ACCESS_CODE_DATA | GDT_ACCESS_ACCESSED)
#define CODE_ACCESS      (CODE_DATA_ACCESS | GDT_ACCESS_EXECUTABLE | GDT_ACCESS_READ_WRITE)
#define DATA_ACCESS      (CODE_DATA_ACCESS | GDT_ACCESS_READ_WRITE)

/*
 * 64-bit code: L=1 and D=0 (D must be 0 when L is set). Data segments keep the
 * conventional flat 4 GiB form (G=1, D/B=1); 64-bit mode ignores it.
 */
#define CODE_FLAGS (GDT_FLAG_GRANULARITY | GDT_FLAG_LONG_MODE)
#define DATA_FLAGS (GDT_FLAG_GRANULARITY | GDT_FLAG_SIZE_32)

void gdt_init(void)
{
    gdt[GDT_INDEX_NULL] = 0;
    gdt[GDT_INDEX_KERNEL_CODE] = gdt_make_segment_descriptor(
        0, GDT_LIMIT_MAX, CODE_ACCESS | GDT_ACCESS_DPL_KERNEL, CODE_FLAGS);
    gdt[GDT_INDEX_KERNEL_DATA] = gdt_make_segment_descriptor(
        0, GDT_LIMIT_MAX, DATA_ACCESS | GDT_ACCESS_DPL_KERNEL, DATA_FLAGS);
    gdt[GDT_INDEX_USER_DATA] = gdt_make_segment_descriptor(
        0, GDT_LIMIT_MAX, DATA_ACCESS | GDT_ACCESS_DPL_USER, DATA_FLAGS);
    gdt[GDT_INDEX_USER_CODE] = gdt_make_segment_descriptor(
        0, GDT_LIMIT_MAX, CODE_ACCESS | GDT_ACCESS_DPL_USER, CODE_FLAGS);

    const struct gdt_pointer pointer = {
        .limit = (uint16_t)(sizeof gdt - 1),
        .base = (uint64_t)(uintptr_t)gdt,
    };
    gdt_load(&pointer, GDT_KERNEL_CODE_SELECTOR, GDT_KERNEL_DATA_SELECTOR);
}
