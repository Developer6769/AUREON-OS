; arch/x86_64/isr_stubs.asm - Entry points for CPU exceptions (vectors 0-31)
; and hardware interrupts IRQ 0-15 (vectors 32-47).
;
; The IDT points each exception vector at its own small stub. The CPU pushes
; an error code for only some exceptions, so each stub first makes the stack
; uniform: stubs for vectors without an error code push a placeholder 0. Every
; stub then pushes its vector number and jumps to isr_common, which saves all
; general-purpose registers and calls the C dispatcher.
;
; Stack on entry to isr_common (growing down), matching struct
; interrupt_frame in interrupt_frame.h:
;
;   ss, rsp, rflags, cs, rip     pushed by the CPU
;   error code                   by the CPU, or 0 pushed by the stub
;   vector                       pushed by the stub
;
; Reference: Intel SDM Vol. 3A, table 7-1 lists which vectors push an error
; code: 8, 10-14, 17, 21, 29 and 30.

bits 64

extern interrupt_dispatch

section .text

; Vector whose exception does not push an error code: push a 0 placeholder.
%macro ISR_NO_ERROR_CODE 1
isr_stub_ %+ %1:
    push qword 0
    push qword %1
    jmp isr_common
%endmacro

; Vector whose exception pushes an error code: only the vector is added.
%macro ISR_WITH_ERROR_CODE 1
isr_stub_ %+ %1:
    push qword %1
    jmp isr_common
%endmacro

ISR_NO_ERROR_CODE    0   ; #DE divide error
ISR_NO_ERROR_CODE    1   ; #DB debug
ISR_NO_ERROR_CODE    2   ; NMI
ISR_NO_ERROR_CODE    3   ; #BP breakpoint
ISR_NO_ERROR_CODE    4   ; #OF overflow
ISR_NO_ERROR_CODE    5   ; #BR bound range exceeded
ISR_NO_ERROR_CODE    6   ; #UD invalid opcode
ISR_NO_ERROR_CODE    7   ; #NM device not available
ISR_WITH_ERROR_CODE  8   ; #DF double fault (error code is always 0)
ISR_NO_ERROR_CODE    9   ; coprocessor segment overrun (reserved)
ISR_WITH_ERROR_CODE  10  ; #TS invalid TSS
ISR_WITH_ERROR_CODE  11  ; #NP segment not present
ISR_WITH_ERROR_CODE  12  ; #SS stack-segment fault
ISR_WITH_ERROR_CODE  13  ; #GP general protection
ISR_WITH_ERROR_CODE  14  ; #PF page fault
ISR_NO_ERROR_CODE    15  ; reserved
ISR_NO_ERROR_CODE    16  ; #MF x87 floating-point error
ISR_WITH_ERROR_CODE  17  ; #AC alignment check
ISR_NO_ERROR_CODE    18  ; #MC machine check
ISR_NO_ERROR_CODE    19  ; #XM SIMD floating-point
ISR_NO_ERROR_CODE    20  ; #VE virtualization exception
ISR_WITH_ERROR_CODE  21  ; #CP control protection
ISR_NO_ERROR_CODE    22  ; reserved
ISR_NO_ERROR_CODE    23  ; reserved
ISR_NO_ERROR_CODE    24  ; reserved
ISR_NO_ERROR_CODE    25  ; reserved
ISR_NO_ERROR_CODE    26  ; reserved
ISR_NO_ERROR_CODE    27  ; reserved
ISR_NO_ERROR_CODE    28  ; #HV hypervisor injection
ISR_WITH_ERROR_CODE  29  ; #VC VMM communication
ISR_WITH_ERROR_CODE  30  ; #SX security exception
ISR_NO_ERROR_CODE    31  ; reserved

; Hardware interrupts IRQ 0-15 (ISA: from the PICs or the I/O APIC) on
; vectors 0x20-0x2f, then the others listed in idt.h. No error code for them.
STUB_COUNT equ 55           ; IDT_STUB_COUNT, checked by idt_init()
%assign vector 32
%rep STUB_COUNT - 32
ISR_NO_ERROR_CODE    vector
%assign vector vector + 1
%endrep

; Save all general-purpose registers, call interrupt_dispatch(frame), restore
; them (including any changes the handler made in the frame), drop the vector
; and error code, and return to the interrupted code.
; System calls from user mode: INT 0x80 (see kernel/process/syscall.h).
global isr_stub_128
ISR_NO_ERROR_CODE    128

; The local APIC's spurious-interrupt vector (0xff, see lapic.c): it needs
; no end of interrupt and no handler, only a return.
global lapic_spurious_stub
lapic_spurious_stub:
    iretq

isr_common:
    push rax
    push rbx
    push rcx
    push rdx
    push rsi
    push rdi
    push rbp
    push r8
    push r9
    push r10
    push r11
    push r12
    push r13
    push r14
    push r15

    mov rdi, rsp            ; argument: struct interrupt_frame *
    cld                     ; the C ABI requires DF=0 at function entry
    call interrupt_dispatch

    pop r15
    pop r14
    pop r13
    pop r12
    pop r11
    pop r10
    pop r9
    pop r8
    pop rbp
    pop rdi
    pop rsi
    pop rdx
    pop rcx
    pop rbx
    pop rax

    add rsp, 16             ; discard vector and error code
    iretq

; Address of each stub, indexed by vector, read by idt_init().
section .rodata
align 8
global isr_stub_table_end
global isr_stub_table
isr_stub_table:
%assign vector 0
%rep STUB_COUNT
    dq isr_stub_ %+ vector
%assign vector vector + 1
%endrep
isr_stub_table_end:

section .note.GNU-stack noalloc noexec nowrite progbits
