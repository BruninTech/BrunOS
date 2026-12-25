bits 64
default rel

extern thread_entry_wrapper

section .text

; void context_switch(uint64_t *old_rsp, uint64_t new_rsp)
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

; void context_enter(uint64_t new_rsp)
global context_enter
context_enter:
    mov rsp, rdi

    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
    pop rbp
    ret

; Entry stub for brand-new kernel threads.
; Expects r12 = entry function pointer, r13 = void *arg.
global thread_trampoline
thread_trampoline:
    mov rdi, r12
    mov rsi, r13
    call thread_entry_wrapper
.halt:
    cli
    hlt
    jmp .halt
