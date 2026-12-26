/*
 * lib/elf.h - Checking an ELF64 executable and reading its segments.
 *
 * Only what the kernel loads: static x86_64 executables, at a fixed address
 * (ET_EXEC) or position-independent (ET_DYN, which relocates itself). Their
 * PT_LOAD segments all lie in the user half of the address space, at or
 * above ELF_LOWEST_ADDRESS (page 0 stays unmapped, so NULL faults), and
 * none of which is both writable and executable (W^X). Every
 * offset and size is checked against the file, so a damaged or hostile
 * file is refused rather than read out of bounds.
 *
 * Pure computation, also compiled into the host-side unit tests
 * (tests/unit/test_elf.c).
 */
#ifndef AUREON_LIB_ELF_H
#define AUREON_LIB_ELF_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ELF_LOWEST_ADDRESS 0x1000ull
#define ELF_USER_END       0x00007ffffffff000ull /* as VMM_USER_END, and for its reason */
#define ELF_MAX_SEGMENTS   16
#define ELF_MOVABLE_END    0x100000000ull /* where a movable image ends at most */

/* Segment permissions (p_flags). */
#define ELF_PF_X 1u
#define ELF_PF_W 2u
#define ELF_PF_R 4u

enum elf_result {
    ELF_OK = 0,
    ELF_TOO_SMALL,     /* shorter than its headers */
    ELF_BAD_MAGIC,     /* not an ELF file */
    ELF_UNSUPPORTED,   /* not a 64-bit little-endian x86_64 executable */
    ELF_BAD_HEADERS,   /* program headers out of the file, or malformed */
    ELF_BAD_SEGMENT,   /* a segment out of the file or of user space */
    ELF_NO_SEGMENTS,   /* nothing to load, or more than ELF_MAX_SEGMENTS */
    ELF_BAD_ENTRY,     /* the entry point is in no executable segment */
    ELF_WRITABLE_CODE, /* a segment is both writable and executable */
};

struct elf_segment {
    uint64_t address;     /* virtual, where it is loaded */
    uint64_t file_offset; /* of its bytes in the file */
    uint64_t file_size;   /* bytes taken from the file */
    uint64_t memory_size; /* bytes in memory; the rest are zero */
    uint32_t flags;       /* ELF_PF_* */
};

struct elf_image {
    bool movable; /* ET_DYN: may be loaded any whole number of pages higher */
    uint64_t entry;
    size_t segment_count;
    struct elf_segment segments[ELF_MAX_SEGMENTS];
};

/* Check the `size` bytes at `data` and describe their PT_LOAD segments. */
enum elf_result elf_parse(const void *data, size_t size, struct elf_image *image);

/* A short description of a result, such as "not an ELF file". */
const char *elf_result_name(enum elf_result result);

#endif /* AUREON_LIB_ELF_H */
