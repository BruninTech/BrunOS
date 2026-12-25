bits 64
default rel

extern thread_entry_wrapper
extern user_thread_entry_wrapper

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

; Entry stub for brand-new Ring 3 user processes.
global user_thread_trampoline
user_thread_trampoline:
    call user_thread_entry_wrapper
.halt:
    cli
    hlt
    jmp .halt

; void enter_userspace(uint64_t entry_rip, uint64_t user_rsp, uint64_t argc, uint64_t argv)
; Transitions to Ring 3 via iretq with rdi=argc, rsi=argv and zeroed other GPRs.
global enter_userspace
enter_userspace:
    cli
    mov ax, 0x1B        ; GDT_USER_DATA | RPL 3
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax

    push qword 0x1B     ; SS
    push rsi            ; RSP
    push qword 0x202    ; RFLAGS (IF=1, reserved bit 1=1)
    push qword 0x23     ; CS (GDT_USER_CODE | RPL 3)
    push rdi            ; RIP

    mov rdi, rdx        ; argc
    mov rsi, rcx        ; argv

    xor rax, rax
    xor rbx, rbx
    xor rcx, rcx
    xor rdx, rdx
    xor rbp, rbp
    xor r8, r8
    xor r9, r9
    xor r10, r10
    xor r11, r11
    xor r12, r12
    xor r13, r13
    xor r14, r14
    xor r15, r15

    iretq
