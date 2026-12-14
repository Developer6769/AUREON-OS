/*
 * AUREON OS kernel linker script (x86_64).
 *
 * The Limine protocol requires the kernel's segments to be mapped at or above
 * 0xffffffff80000000, the top 2 GiB of the 64-bit address space. Linking there
 * lets the compiler use -mcmodel=kernel, which emits 32-bit sign-extended
 * absolute addresses (shorter, faster code than the large code model).
 *
 * Each segment gets its own PT_LOAD program header with explicit permissions,
 * so Limine maps code read+execute, read-only data read-only, and writable
 * data non-executable (W^X from the very first instruction).
 */

OUTPUT_FORMAT(elf64-x86-64)
ENTRY(kmain)

/* ELF segment permission bits (p_flags): PF_X = 1, PF_W = 2, PF_R = 4. */
PHDRS
{
    limine_requests PT_LOAD FLAGS(0x06); /* R W  - Limine writes responses here */
    text            PT_LOAD FLAGS(0x05); /* R  X */
    rodata          PT_LOAD FLAGS(0x04); /* R    */
    data            PT_LOAD FLAGS(0x06); /* R W  */
}

SECTIONS
{
    . = 0xffffffff80000000;

    /*
     * Section boundary symbols, used by mm/vmm.c to map each part of the
     * kernel with its own permissions. Every boundary is page-aligned.
     */
    __kernel_start = .;

    /*
     * Limine scans only the region between the start and end markers for
     * request structures, so they are grouped into one section in order.
     * KEEP() stops --gc-sections from discarding them: nothing in the kernel
     * references the markers, the bootloader does.
     */
    .limine_requests : {
        KEEP(*(.limine_requests_start))
        KEEP(*(.limine_requests))
        KEEP(*(.limine_requests_end))
    } :limine_requests

    /* Page-align each segment so their permissions never share a page. */
    . = ALIGN(CONSTANT(MAXPAGESIZE));
    __text_start = .;

    .text : {
        *(.text .text.*)
    } :text

    . = ALIGN(CONSTANT(MAXPAGESIZE));
    __text_end = .;
    __rodata_start = .;

    .rodata : {
        *(.rodata .rodata.*)
    } :rodata

    .note.gnu.build-id : {
        *(.note.gnu.build-id)
    } :rodata

    . = ALIGN(CONSTANT(MAXPAGESIZE));
    __rodata_end = .;
    __data_start = .;

    /* Some linkers always emit a GOT even for non-PIC static code. */
    .got : {
        *(.got)
    } :data

    .got.plt : {
        *(.got.plt)
    } :data

    .data : {
        *(.data .data.*)
    } :data

    /* .bss must be last in :data so its zeros occupy memory, not file space. */
    .bss : {
        *(.bss .bss.*)
        *(COMMON)
    } :data

    . = ALIGN(CONSTANT(MAXPAGESIZE));
    __data_end = .;
    __kernel_end = .;

    /*
     * Unwind tables are useless without a C++ runtime/exception support, and
     * stray .note sections can create unexpected extra segments.
     */
    /DISCARD/ : {
        *(.eh_frame*)
        *(.note .note.*)
    }
}
