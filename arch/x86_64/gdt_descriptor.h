/*
 * arch/x86_64/gdt_descriptor.h - Encoding of x86 segment descriptors.
 *
 * A segment descriptor is an 8-byte GDT entry. Its fields are scattered across
 * the entry for backwards compatibility with the 80286:
 *
 *   bits  0-15  limit[15:0]
 *   bits 16-39  base[23:0]
 *   bits 40-47  access byte  (present, privilege level, type)
 *   bits 48-51  limit[19:16]
 *   bits 52-55  flags        (granularity, size, long mode)
 *   bits 56-63  base[31:24]
 *
 * In 64-bit mode the CPU ignores base and limit for code and data segments
 * (except FS/GS bases, which are set through MSRs), but the access byte and
 * flags still decide privilege level, and whether a code segment runs 64-bit.
 *
 * This header is pure computation with no hardware access, so it is also
 * compiled into the host-side unit tests (tests/unit/test_gdt_descriptor.c).
 *
 * Reference: Intel SDM Vol. 3A, section 3.4.5 "Segment Descriptors".
 */
#ifndef AUREON_ARCH_X86_64_GDT_DESCRIPTOR_H
#define AUREON_ARCH_X86_64_GDT_DESCRIPTOR_H

#include <stdint.h>

/* Access byte bits. */
#define GDT_ACCESS_ACCESSED   0x01 /* set by the CPU on first use unless preset */
#define GDT_ACCESS_READ_WRITE 0x02 /* code: readable; data: writable */
#define GDT_ACCESS_EXECUTABLE 0x08 /* code segment (otherwise data) */
#define GDT_ACCESS_CODE_DATA  0x10 /* "S" bit: code/data, not a system segment */
#define GDT_ACCESS_DPL_KERNEL 0x00 /* descriptor privilege level 0 */
#define GDT_ACCESS_DPL_USER   0x60 /* descriptor privilege level 3 */
#define GDT_ACCESS_PRESENT    0x80

/* Flag nibble bits (descriptor bits 52-55, given here as a 4-bit value). */
#define GDT_FLAG_LONG_MODE   0x2 /* "L": 64-bit code segment */
#define GDT_FLAG_SIZE_32     0x4 /* "D/B": 32-bit segment; must be 0 when L=1 */
#define GDT_FLAG_GRANULARITY 0x8 /* "G": limit counts 4 KiB pages, not bytes */

/* Largest value of the 20-bit limit field. */
#define GDT_LIMIT_MAX 0xFFFFFu

/*
 * Build an 8-byte code/data segment descriptor. Bits of `limit` above bit 19
 * and of `flags` above bit 3 do not fit their fields and are discarded.
 */
static inline uint64_t gdt_make_segment_descriptor(uint32_t base, uint32_t limit, uint8_t access,
                                                   uint8_t flags)
{
    uint64_t descriptor = 0;

    descriptor |= (uint64_t)(limit & 0xFFFFu);
    descriptor |= (uint64_t)(base & 0xFFFFFFu) << 16;
    descriptor |= (uint64_t)access << 40;
    descriptor |= (uint64_t)((limit >> 16) & 0xFu) << 48;
    descriptor |= (uint64_t)(flags & 0xFu) << 52;
    descriptor |= (uint64_t)((base >> 24) & 0xFFu) << 56;
    return descriptor;
}

/*
 * System descriptor types (access byte bits 0-3 when the "S" bit is clear).
 * LTR requires an *available* TSS and the CPU then changes the type to *busy*
 * in the GDT itself; loading a busy TSS raises #GP.
 */
#define GDT_SYSTEM_TYPE_TSS_AVAILABLE 0x9
#define GDT_SYSTEM_TYPE_TSS_BUSY      0xB
#define GDT_SYSTEM_TYPE_MASK          0xF

/*
 * A 64-bit system descriptor (TSS or LDT) is 16 bytes and occupies two GDT
 * slots: the low half has the code/data layout, and the high half holds bits
 * 32-63 of the base address (its upper 32 bits are reserved and must be 0).
 */
struct gdt_system_descriptor {
    uint64_t low;
    uint64_t high;
};

/*
 * Build a present, ring-0, available 64-bit TSS descriptor for a TSS at
 * `base` whose size in bytes is `limit` + 1. Byte granularity is used, so the
 * limit must fit in 20 bits (a TSS is far smaller).
 */
static inline struct gdt_system_descriptor gdt_make_tss_descriptor(uint64_t base, uint32_t limit)
{
    const uint8_t access =
        GDT_ACCESS_PRESENT | GDT_ACCESS_DPL_KERNEL | GDT_SYSTEM_TYPE_TSS_AVAILABLE;
    const struct gdt_system_descriptor descriptor = {
        .low = gdt_make_segment_descriptor((uint32_t)(base & 0xFFFFFFFFu), limit, access, 0),
        .high = base >> 32,
    };
    return descriptor;
}

/* Extract the system type (e.g. GDT_SYSTEM_TYPE_TSS_BUSY) from a descriptor's low half. */
static inline uint8_t gdt_descriptor_system_type(uint64_t low)
{
    return (uint8_t)((low >> 40) & GDT_SYSTEM_TYPE_MASK);
}

#endif /* AUREON_ARCH_X86_64_GDT_DESCRIPTOR_H */
