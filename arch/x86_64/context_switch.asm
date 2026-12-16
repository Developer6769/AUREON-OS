; arch/x86_64/context_switch.asm - Switching between kernel threads.
;
; void context_switch(uint64_t *save_rsp, uint64_t new_rsp)
;
; Push the callee-saved registers on the current stack, store RSP in
; *save_rsp, load new_rsp and pop the next thread's registers from it, then
; return into that thread: to where it called context_switch(), or, for a
; new thread, to context_switch_start below. The caller-saved registers need
; no saving: the C caller already expects them clobbered by the call.
;
; Call with interrupts disabled. The interrupt flag is not switched here:
; each thread restores its own when it leaves the scheduler.

bits 64

extern sched_thread_start

section .text

global context_switch
context_switch:
    push rbp
    push rbx
    push r12
    push r13
    push r14
    push r15
    mov [rdi], rsp
    mov rsp, rsi
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
    pop rbp
    ret

; A new thread's first return lands here, with its entry function in r12
; and the argument in r13 (see sched_spawn()). RSP is 16-byte aligned, as
; the call below needs.
global context_switch_start
context_switch_start:
    mov rdi, r12
    mov rsi, r13
    call sched_thread_start
    ud2                     ; sched_thread_start() never returns

; void enter_user_mode(uint64_t rip, uint64_t rsp, uint64_t rdi, uint64_t rsi)
;
; Leave the kernel for ring 3 for good: an IRETQ to `rip` on user stack
; `rsp`, with interrupts enabled and the two arguments in RDI and RSI. The
; other registers are cleared, so no kernel values reach user code. The
; address space must already be loaded, and TSS.RSP0 set.
USER_DATA_SELECTOR equ 0x18 | 3
USER_CODE_SELECTOR equ 0x20 | 3
RFLAGS_IF          equ 0x202

global enter_user_mode
enter_user_mode:
    push qword USER_DATA_SELECTOR   ; SS
    push rsi                        ; RSP
    push qword RFLAGS_IF            ; RFLAGS
    push qword USER_CODE_SELECTOR   ; CS
    push rdi                        ; RIP
    mov rdi, rdx
    mov rsi, rcx
    xor eax, eax
    xor ebx, ebx
    xor ecx, ecx
    xor edx, edx
    xor ebp, ebp
    xor r8d, r8d
    xor r9d, r9d
    xor r10d, r10d
    xor r11d, r11d
    xor r12d, r12d
    xor r13d, r13d
    xor r14d, r14d
    xor r15d, r15d
    iretq

section .note.GNU-stack noalloc noexec nowrite progbits
