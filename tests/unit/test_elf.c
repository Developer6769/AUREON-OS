/*
 * tests/unit/test_elf.c - Host tests for lib/elf.c, on hand-built files.
 */
#include "lib/elf.h"

#include "unit_test.h"

#include <string.h>

static uint8_t file[4096];

static void put(size_t offset, uint64_t value, unsigned int bytes)
{
    for (unsigned int i = 0; i < bytes; i++) {
        file[offset + i] = (uint8_t)(value >> (8 * i));
    }
}

/* Program header `index` at offset 64. */
static void segment(unsigned int index, uint32_t type, uint32_t flags, uint64_t offset,
                    uint64_t address, uint64_t file_size, uint64_t memory_size)
{
    const size_t ph = 64 + 56 * (size_t)index;
    put(ph, type, 4);
    put(ph + 4, flags, 4);
    put(ph + 8, offset, 8);
    put(ph + 16, address, 8);
    put(ph + 24, address, 8);
    put(ph + 32, file_size, 8);
    put(ph + 40, memory_size, 8);
}

/* A valid two-segment executable: code at 0x400000, data at 0x401000. */
static void build(void)
{
    memset(file, 0, sizeof file);
    memcpy(file,
           "\x7f"
           "ELF",
           4);
    file[4] = 2;
    file[5] = 1;
    file[6] = 1;
    put(16, 2, 2);  /* ET_EXEC */
    put(18, 62, 2); /* x86_64 */
    put(20, 1, 4);
    put(24, 0x400010, 8);
    put(32, 64, 8);
    put(54, 56, 2);
    put(56, 3, 2);
    segment(0, 1, ELF_PF_R | ELF_PF_X, 0x200, 0x400000, 0x100, 0x100);
    segment(1, 4, 0, 0, 0, 0, 0); /* PT_NOTE: skipped */
    segment(2, 1, ELF_PF_R | ELF_PF_W, 0x300, 0x401000, 0x10, 0x2000);
}

static enum elf_result parse(size_t size, struct elf_image *image)
{
    return elf_parse(file, size, image);
}

int main(void)
{
    struct elf_image image;
    build();
    CHECK_EQ(parse(sizeof file, &image), ELF_OK);
    CHECK_EQ(image.entry, 0x400010);
    CHECK_EQ(image.segment_count, 2);
    CHECK_EQ(image.segments[0].address, 0x400000);
    CHECK_EQ(image.segments[0].file_offset, 0x200);
    CHECK_EQ(image.segments[0].flags, ELF_PF_R | ELF_PF_X);
    CHECK_EQ(image.segments[1].memory_size, 0x2000);
    CHECK_EQ(image.segments[1].file_size, 0x10);

    CHECK_EQ(parse(63, &image), ELF_TOO_SMALL);
    file[1] = 'X';
    CHECK_EQ(parse(sizeof file, &image), ELF_BAD_MAGIC);
    build();
    file[4] = 1; /* 32-bit */
    CHECK_EQ(parse(sizeof file, &image), ELF_UNSUPPORTED);
    build();
    CHECK_EQ(parse(sizeof file, &image), ELF_OK);
    CHECK_EQ(image.movable, 0);
    put(16, 3, 2); /* ET_DYN */
    CHECK_EQ(parse(sizeof file, &image), ELF_OK);
    CHECK_EQ(image.movable, 1);
    segment(2, 1, ELF_PF_R | ELF_PF_W, 0x300, 0xfffff000, 0x10, 0x1001); /* past 4 GiB */
    CHECK_EQ(parse(sizeof file, &image), ELF_BAD_SEGMENT);
    build();
    put(16, 1, 2); /* ET_REL */
    CHECK_EQ(parse(sizeof file, &image), ELF_UNSUPPORTED);
    build();
    put(18, 3, 2); /* i386 */
    CHECK_EQ(parse(sizeof file, &image), ELF_UNSUPPORTED);
    build();
    put(56, 100, 2); /* headers run past the end */
    CHECK_EQ(parse(sizeof file, &image), ELF_BAD_HEADERS);
    CHECK_EQ(parse(64 + 56 * 3, &image), ELF_BAD_HEADERS);
    build();
    CHECK_EQ(parse(0x250, &image), ELF_BAD_SEGMENT); /* the data is cut off */
    build();
    put(54, 32, 2);
    CHECK_EQ(parse(sizeof file, &image), ELF_BAD_HEADERS);
    build();
    put(32, (uint64_t)-1, 8);
    CHECK_EQ(parse(sizeof file, &image), ELF_BAD_HEADERS);

    /* Segments: past the file, in the kernel half, at page 0, overlapping. */
    build();
    segment(0, 1, ELF_PF_X, 0xf80, 0x400000, 0x100, 0x100);
    CHECK_EQ(parse(sizeof file, &image), ELF_BAD_SEGMENT);
    build();
    segment(0, 1, ELF_PF_X, 0x200, 0x400000, 0x200, 0x100); /* file > memory */
    CHECK_EQ(parse(sizeof file, &image), ELF_BAD_SEGMENT);
    build();
    segment(0, 1, ELF_PF_X, 0x200, 0xffffffff80000000ull, 0x100, 0x100);
    CHECK_EQ(parse(sizeof file, &image), ELF_BAD_SEGMENT);
    build();
    segment(0, 1, ELF_PF_X, 0x200, 0x7ffffffff000ull, 0x100, 0x2000);
    CHECK_EQ(parse(sizeof file, &image), ELF_BAD_SEGMENT);
    build();
    segment(0, 1, ELF_PF_X, 0x200, 0x7ffffffff000ull, 0x100, 0x100); /* the last page */
    CHECK_EQ(parse(sizeof file, &image), ELF_BAD_SEGMENT);
    build();
    segment(0, 1, ELF_PF_X, 0x200, 0x0, 0x100, 0x100);
    CHECK_EQ(parse(sizeof file, &image), ELF_BAD_SEGMENT);
    build();
    segment(2, 1, ELF_PF_W, 0x300, 0x400800, 0x10, 0x10); /* same page as the code */
    CHECK_EQ(parse(sizeof file, &image), ELF_BAD_SEGMENT);
    build();
    segment(2, 1, ELF_PF_W, 0x300, 0x3ff000, 0x10, 0x1001); /* runs into it */
    CHECK_EQ(parse(sizeof file, &image), ELF_BAD_SEGMENT);

    /* W^X: a segment both writable and executable is refused. */
    build();
    segment(0, 1, ELF_PF_R | ELF_PF_W | ELF_PF_X, 0x200, 0x400000, 0x100, 0x100);
    CHECK_EQ(parse(sizeof file, &image), ELF_WRITABLE_CODE);
    build();
    segment(2, 1, ELF_PF_W | ELF_PF_X, 0x300, 0x401000, 0x10, 0x2000);
    CHECK_EQ(parse(sizeof file, &image), ELF_WRITABLE_CODE);
    CHECK_EQ(strcmp(elf_result_name(ELF_WRITABLE_CODE), "unknown error") != 0, 1);

    /* The entry point must be in executable memory. */
    build();
    put(24, 0x401000, 8);
    CHECK_EQ(parse(sizeof file, &image), ELF_BAD_ENTRY);
    build();
    put(24, 0x400100, 8); /* just past the code */
    CHECK_EQ(parse(sizeof file, &image), ELF_BAD_ENTRY);
    build();
    segment(0, 4, 0, 0, 0, 0, 0);
    segment(2, 4, 0, 0, 0, 0, 0);
    CHECK_EQ(parse(sizeof file, &image), ELF_NO_SEGMENTS);
    CHECK_EQ(strcmp(elf_result_name(ELF_BAD_MAGIC), "not an ELF file"), 0);

    UNIT_TEST_MAIN_END("elf");
}
