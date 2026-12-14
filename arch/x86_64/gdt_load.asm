; arch/x86_64/gdt_load.asm - Install a GDT and reload all segment registers.
;
; void gdt_load(const struct cpu_descriptor_table_pointer *pointer,  ; rdi
;               uint16_t code_selector,                              ; si
;               uint16_t data_selector);                             ; dx
;
; Loading GDTR alone changes nothing visible: each segment register keeps the
; descriptor the CPU cached when it was last loaded, which still comes from the
; bootloader's table. Every register must be reloaded to use the new GDT.
;
; CS cannot be written with MOV. A far return (RETFQ) pops a new RIP and CS
; from the stack, so this pushes the code selector and the address of the next
; instruction, then "returns" to it with the new CS loaded.
;
; Clobbers rax and rsi only (both caller-saved in the System V ABI).
; Interrupts must be disabled by the caller.

bits 64

section .text

global gdt_load
gdt_load:
    lgdt [rdi]

    ; Data segments, including the stack segment, use the kernel data selector.
    mov ax, dx
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax

    ; Reload CS: build a far return frame [RIP, CS] and return into it.
    movzx rsi, si
    push rsi
    lea rax, [rel .reload_cs_done]
    push rax
    o64 retf

.reload_cs_done:
    ret

; Mark the stack as non-executable; without this note some linkers assume an
; executable stack is required.
section .note.GNU-stack noalloc noexec nowrite progbits
