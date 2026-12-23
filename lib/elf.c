/*
 * lib/elf.c - Checking an ELF64 executable. See elf.h.
 */
#include "lib/elf.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define EHDR_SIZE 64
#define PHDR_SIZE 56

#define ET_EXEC     2
#define ET_DYN      3
#define EM_X86_64   62
#define PT_LOAD     1
#define ELFCLASS64  2
#define ELFDATA2LSB 1

/* Little-endian fields, read byte by byte: no alignment assumed. */
static uint64_t read_le(const uint8_t *p, unsigned int bytes)
{
    uint64_t value = 0;
    for (unsigned int i = bytes; i > 0; i--) {
        value = (value << 8) | p[i - 1];
    }
    return value;
}

enum elf_result elf_parse(const void *data, size_t size, struct elf_image *image)
{
    const uint8_t *file = data;
    image->entry = 0;
    image->segment_count = 0;
    if (size < EHDR_SIZE) {
        return ELF_TOO_SMALL;
    }
    if (file[0] != 0x7f || file[1] != 'E' || file[2] != 'L' || file[3] != 'F') {
        return ELF_BAD_MAGIC;
    }
    if (file[4] != ELFCLASS64 || file[5] != ELFDATA2LSB || file[6] != 1 ||
        (read_le(file + 16, 2) != ET_EXEC && read_le(file + 16, 2) != ET_DYN) ||
        read_le(file + 18, 2) != EM_X86_64 || read_le(file + 20, 4) != 1) {
        return ELF_UNSUPPORTED;
    }
    image->movable = read_le(file + 16, 2) == ET_DYN;
    const uint64_t highest = image->movable ? ELF_MOVABLE_END : ELF_USER_END;
    const uint64_t entry = read_le(file + 24, 8);
    const uint64_t phoff = read_le(file + 32, 8);
    const uint64_t phentsize = read_le(file + 54, 2);
    const uint64_t phnum = read_le(file + 56, 2);
    if (phentsize != PHDR_SIZE || phoff > size || phnum > (size - phoff) / PHDR_SIZE) {
        return ELF_BAD_HEADERS;
    }
    bool entry_found = false;
    for (uint64_t i = 0; i < phnum; i++) {
        const uint8_t *ph = file + phoff + i * PHDR_SIZE;
        if (read_le(ph, 4) != PT_LOAD) {
            continue;
        }
        struct elf_segment segment = {
            .flags = (uint32_t)read_le(ph + 4, 4),
            .file_offset = read_le(ph + 8, 8),
            .address = read_le(ph + 16, 8),
            .file_size = read_le(ph + 32, 8),
            .memory_size = read_le(ph + 40, 8),
        };
        if (segment.file_size > segment.memory_size || segment.file_offset > size ||
            segment.file_size > size - segment.file_offset ||
            segment.address < ELF_LOWEST_ADDRESS || segment.address >= highest ||
            segment.memory_size > highest - segment.address) {
            return ELF_BAD_SEGMENT;
        }
        /* W^X: code that can be rewritten is refused, not loaded. */
        if ((segment.flags & ELF_PF_W) != 0 && (segment.flags & ELF_PF_X) != 0) {
            return ELF_WRITABLE_CODE;
        }
        /* No two segments may share a page: each is mapped on its own. */
        const uint64_t first_page = segment.address & ~0xfffull;
        const uint64_t end = segment.address + segment.memory_size;
        for (size_t j = 0; j < image->segment_count; j++) {
            const struct elf_segment *other = &image->segments[j];
            const uint64_t other_first = other->address & ~0xfffull;
            const uint64_t other_end = other->address + other->memory_size;
            if (first_page < ((other_end + 0xfff) & ~0xfffull) &&
                other_first < ((end + 0xfff) & ~0xfffull)) {
                return ELF_BAD_SEGMENT;
            }
        }
        if (image->segment_count == ELF_MAX_SEGMENTS) {
            return ELF_NO_SEGMENTS;
        }
        if ((segment.flags & ELF_PF_X) != 0 && entry >= segment.address &&
            entry - segment.address < segment.memory_size) {
            entry_found = true;
        }
        image->segments[image->segment_count++] = segment;
    }
    if (image->segment_count == 0) {
        return ELF_NO_SEGMENTS;
    }
    if (!entry_found) {
        return ELF_BAD_ENTRY;
    }
    image->entry = entry;
    return ELF_OK;
}

const char *elf_result_name(enum elf_result result)
{
    switch (result) {
    case ELF_OK:
        return "ok";
    case ELF_TOO_SMALL:
        return "file too small";
    case ELF_BAD_MAGIC:
        return "not an ELF file";
    case ELF_UNSUPPORTED:
        return "not a 64-bit x86_64 executable";
    case ELF_BAD_HEADERS:
        return "bad program headers";
    case ELF_BAD_SEGMENT:
        return "bad segment";
    case ELF_NO_SEGMENTS:
        return "no loadable segments, or too many";
    case ELF_BAD_ENTRY:
        return "entry point outside the code";
    case ELF_WRITABLE_CODE:
        return "a segment is both writable and executable";
    }
    return "unknown error";
}
