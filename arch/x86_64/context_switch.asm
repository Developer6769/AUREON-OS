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
