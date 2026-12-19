/*
 * arch/x86_64/gdt.c - The kernel's Global Descriptor Table. See gdt.h.
 */
#include "arch/x86_64/gdt.h"

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/gdt_descriptor.h"
#include "arch/x86_64/smp.h"
#include "kernel/panic.h"

#include <stdint.h>

enum gdt_index {
    GDT_INDEX_NULL = 0,
    GDT_INDEX_KERNEL_CODE,
    GDT_INDEX_KERNEL_DATA,
    GDT_INDEX_USER_DATA,
    GDT_INDEX_USER_CODE,
    GDT_INDEX_TSS_LOW, /* a TSS descriptor is 16 bytes: two consecutive slots */
    GDT_INDEX_TSS_HIGH,
    /* Then one TSS descriptor for each other CPU (smp.c). */
    GDT_ENTRY_COUNT = GDT_INDEX_TSS_LOW + 2 * SMP_CPU_MAX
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
_Static_assert(SELECTOR_MATCHES_INDEX(GDT_TSS_SELECTOR, GDT_INDEX_TSS_LOW),
               "TSS selector does not match its GDT index");

/* Implemented in gdt_load.asm. */
void gdt_load(const struct cpu_descriptor_table_pointer *pointer, uint16_t code_selector,
              uint16_t data_selector);

/*
 * The table lives in writable memory (.bss), not read-only data: the CPU sets
 * the "busy" bit in the TSS descriptor when the task register is loaded, so a
 * read-only GDT would page-fault on LTR. The accessed bit is preset in every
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
    /* Not present until gdt_install_tss(); loading one before then faults. */
    for (unsigned int i = GDT_INDEX_TSS_LOW; i < GDT_ENTRY_COUNT; i++) {
        gdt[i] = 0;
    }
    gdt_load_this_cpu();
}

void gdt_load_this_cpu(void)
{
    const struct cpu_descriptor_table_pointer pointer = {
        .limit = (uint16_t)(sizeof gdt - 1),
        .base = (uint64_t)(uintptr_t)gdt,
    };
    gdt_load(&pointer, GDT_KERNEL_CODE_SELECTOR, GDT_KERNEL_DATA_SELECTOR);
}

uint16_t gdt_install_cpu_tss(unsigned int cpu, uint64_t base, uint32_t limit)
{
    if (cpu == 0 || cpu >= SMP_CPU_MAX) {
        panic("gdt_install_cpu_tss: no TSS slot for that CPU");
    }
    const unsigned int index = GDT_INDEX_TSS_LOW + 2 * cpu;
    const struct gdt_system_descriptor descriptor = gdt_make_tss_descriptor(base, limit);
    gdt[index] = descriptor.low;
    gdt[index + 1] = descriptor.high;
    return (uint16_t)(index << GDT_SELECTOR_INDEX_SHIFT);
}

void gdt_install_tss(uint64_t base, uint32_t limit)
{
    const struct gdt_system_descriptor descriptor = gdt_make_tss_descriptor(base, limit);

    gdt[GDT_INDEX_TSS_LOW] = descriptor.low;
    gdt[GDT_INDEX_TSS_HIGH] = descriptor.high;
}

uint8_t gdt_tss_descriptor_type(void)
{
    /* Volatile read: the CPU, not this program, sets the busy bit during LTR. */
    const volatile uint64_t *entry = &gdt[GDT_INDEX_TSS_LOW];
    return gdt_descriptor_system_type(*entry);
}
