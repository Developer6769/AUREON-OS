/*
 * user/lib/user.ld - Layout of a user program: code, then read-only data and
 * writable data, each in its own segment starting on a new page, so each gets
 * exactly its own permissions.
 *
 * Position-independent: the addresses count from 0, and the kernel adds a
 * random base. What has to know its own address at run time is listed in
 * .rela.dyn, which crt0.c applies. The first page stays free, for NULL.
 */
ENTRY(_start)

PHDRS
{
    text   PT_LOAD FLAGS(5); /* R X */
    rodata PT_LOAD FLAGS(4); /* R */
    data   PT_LOAD FLAGS(6); /* R W */
}

SECTIONS
{
    . = 0x1000;
    __image_start = .;
    .text : { *(.text .text.*) } :text

    . = ALIGN(4096);
    .rodata : { *(.rodata .rodata.*) } :rodata
    .rela.dyn : {
        __rela_start = .;
        *(.rela.dyn .rela.*)
        __rela_end = .;
    } :rodata
    .dynsym : { *(.dynsym) } :rodata
    .dynstr : { *(.dynstr) } :rodata
    .gnu.hash : { *(.gnu.hash) } :rodata
    .hash : { *(.hash) } :rodata

    . = ALIGN(4096);
    .data : { *(.data .data.*) } :data
    .got : { *(.got .got.*) } :data
    .dynamic : { *(.dynamic) } :data
    .bss : { *(.bss .bss.*) *(COMMON) } :data

    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
