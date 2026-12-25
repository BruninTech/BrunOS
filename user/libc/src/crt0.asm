bits 64
default rel

extern main
extern exit

section .text
global _start
_start:
    xor rbp, rbp
    call main
    mov rdi, rax
    call exit
.hang:
    jmp .hang
