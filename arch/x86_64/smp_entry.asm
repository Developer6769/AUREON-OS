; arch/x86_64/smp_entry.asm - Where an application processor leaves the
; bootloader. Limine calls goto_address(info) in long mode, on its own page
; tables and stack, both in bootloader memory the kernel will reclaim. Take
; the kernel's struct smp_cpu from info->extra_argument, turn on no-execute
; (the kernel's page tables use it), switch to the kernel's page tables and
; this CPU's own stack, then go on in C.

bits 64
default rel

section .text

extern smp_ap_main
extern smp_kernel_cr3

MSR_EFER        equ 0xc0000080
EFER_NXE        equ 1 << 11
INFO_EXTRA_ARG  equ 24              ; offsetof(struct limine_mp_info, extra_argument)

global smp_ap_entry
smp_ap_entry:
    cli
    mov rdi, [rdi + INFO_EXTRA_ARG] ; struct smp_cpu *, read while still mapped
    mov ecx, MSR_EFER
    rdmsr
    or eax, EFER_NXE
    wrmsr
    mov rax, [smp_kernel_cr3]
    mov cr3, rax
    mov rsp, [rdi]                  ; smp_cpu.stack_top
    xor ebp, ebp
    call smp_ap_main                ; does not return
.hang:
    hlt
    jmp .hang

section .note.GNU-stack noalloc noexec nowrite progbits
