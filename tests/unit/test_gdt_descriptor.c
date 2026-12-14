/*
 * tests/unit/test_gdt_descriptor.c - Host tests for segment descriptor encoding.
 *
 * The expected values are the well-known flat 64-bit descriptors (as used by
 * most x86_64 kernels, e.g. 0x00AF9A000000FFFF for kernel code), adjusted for
 * the accessed bit that AUREON OS presets (0x9A -> 0x9B, and so on).
 */
#include "arch/x86_64/gdt_descriptor.h"
#include "unit_test.h"

#define KERNEL_CODE_ACCESS                                                                         \
    (GDT_ACCESS_PRESENT | GDT_ACCESS_DPL_KERNEL | GDT_ACCESS_CODE_DATA | GDT_ACCESS_EXECUTABLE |   \
     GDT_ACCESS_READ_WRITE | GDT_ACCESS_ACCESSED)
#define KERNEL_DATA_ACCESS                                                                         \
    (GDT_ACCESS_PRESENT | GDT_ACCESS_DPL_KERNEL | GDT_ACCESS_CODE_DATA | GDT_ACCESS_READ_WRITE |   \
     GDT_ACCESS_ACCESSED)
#define USER_CODE_ACCESS                                                                           \
    (GDT_ACCESS_PRESENT | GDT_ACCESS_DPL_USER | GDT_ACCESS_CODE_DATA | GDT_ACCESS_EXECUTABLE |     \
     GDT_ACCESS_READ_WRITE | GDT_ACCESS_ACCESSED)
#define USER_DATA_ACCESS                                                                           \
    (GDT_ACCESS_PRESENT | GDT_ACCESS_DPL_USER | GDT_ACCESS_CODE_DATA | GDT_ACCESS_READ_WRITE |     \
     GDT_ACCESS_ACCESSED)

#define CODE_FLAGS (GDT_FLAG_GRANULARITY | GDT_FLAG_LONG_MODE)
#define DATA_FLAGS (GDT_FLAG_GRANULARITY | GDT_FLAG_SIZE_32)

static void test_access_byte_values(void)
{
    CHECK_EQ(KERNEL_CODE_ACCESS, 0x9B);
    CHECK_EQ(KERNEL_DATA_ACCESS, 0x93);
    CHECK_EQ(USER_CODE_ACCESS, 0xFB);
    CHECK_EQ(USER_DATA_ACCESS, 0xF3);
}

static void test_flat_64bit_descriptors(void)
{
    CHECK_EQ(gdt_make_segment_descriptor(0, GDT_LIMIT_MAX, KERNEL_CODE_ACCESS, CODE_FLAGS),
             0x00AF9B000000FFFFull);
    CHECK_EQ(gdt_make_segment_descriptor(0, GDT_LIMIT_MAX, KERNEL_DATA_ACCESS, DATA_FLAGS),
             0x00CF93000000FFFFull);
    CHECK_EQ(gdt_make_segment_descriptor(0, GDT_LIMIT_MAX, USER_CODE_ACCESS, CODE_FLAGS),
             0x00AFFB000000FFFFull);
    CHECK_EQ(gdt_make_segment_descriptor(0, GDT_LIMIT_MAX, USER_DATA_ACCESS, DATA_FLAGS),
             0x00CFF3000000FFFFull);
}

static void test_null_descriptor(void)
{
    CHECK_EQ(gdt_make_segment_descriptor(0, 0, 0, 0), 0);
}

static void test_base_and_limit_are_split_correctly(void)
{
    /* base 0x12345678 -> bits 16-39 = 0x345678, bits 56-63 = 0x12;
     * limit 0xABCDE   -> bits 0-15 = 0xBCDE,   bits 48-51 = 0xA. */
    CHECK_EQ(gdt_make_segment_descriptor(0x12345678u, 0xABCDEu, 0, 0), 0x120A00345678BCDEull);
}

static void test_oversized_fields_are_truncated(void)
{
    /* Limit bits above 19 and flag bits above 3 must not leak into
     * neighbouring fields (access byte and base[31:24]). */
    CHECK_EQ(gdt_make_segment_descriptor(0, 0xFFFFFFFFu, 0, 0), 0x000F00000000FFFFull);
    CHECK_EQ(gdt_make_segment_descriptor(0, 0, 0, 0xFF), 0x00F0000000000000ull);
}

static void test_tss_descriptor_higher_half(void)
{
    /* A TSS at 0xffffffff80004000 with the 104-byte (limit 0x67) layout:
     * low half: base[31:24]=0x80, flags=0, limit[19:16]=0, access=0x89,
     *           base[23:0]=0x004000, limit[15:0]=0x0067;
     * high half: base[63:32]. */
    const struct gdt_system_descriptor descriptor =
        gdt_make_tss_descriptor(0xffffffff80004000ull, 0x67);

    CHECK_EQ(descriptor.low, 0x8000890040000067ull);
    CHECK_EQ(descriptor.high, 0x00000000ffffffffull);
}

static void test_tss_descriptor_every_base_byte(void)
{
    /* Distinct bytes show each part of the base lands in the right place. */
    const struct gdt_system_descriptor descriptor =
        gdt_make_tss_descriptor(0x1122334455667788ull, 0x67);

    CHECK_EQ(descriptor.low, 0x5500896677880067ull);
    CHECK_EQ(descriptor.high, 0x0000000011223344ull);
}

static void test_tss_descriptor_type(void)
{
    const struct gdt_system_descriptor descriptor = gdt_make_tss_descriptor(0, 0x67);

    CHECK_EQ(gdt_descriptor_system_type(descriptor.low), GDT_SYSTEM_TYPE_TSS_AVAILABLE);
    /* What the CPU writes back after LTR: busy type, everything else equal. */
    CHECK_EQ(gdt_descriptor_system_type(descriptor.low | (0x2ull << 40)), GDT_SYSTEM_TYPE_TSS_BUSY);
}

int main(void)
{
    test_access_byte_values();
    test_flat_64bit_descriptors();
    test_null_descriptor();
    test_base_and_limit_are_split_correctly();
    test_oversized_fields_are_truncated();
    test_tss_descriptor_higher_half();
    test_tss_descriptor_every_base_byte();
    test_tss_descriptor_type();
    UNIT_TEST_MAIN_END("gdt_descriptor");
}
