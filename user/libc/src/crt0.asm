bits 64
default rel

extern main
extern exit

section .text
global _start
_start:
    xor rbp, rbp
    and rsp, -16    ; preserve ABI 16-byte alignment (rdi=argc, rsi=argv intact)
    call main
    mov rdi, rax
    call exit
.hang:
    jmp .hang
