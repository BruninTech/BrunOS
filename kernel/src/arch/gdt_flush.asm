bits 64
default rel

section .text

global gdt_load
gdt_load:
    lgdt [rdi]
    mov ax, 0x10        ; GDT_KERNEL_DATA
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    pop rax             ; return RIP
    push qword 0x08     ; GDT_KERNEL_CODE
    push rax
    retfq

global tss_load
tss_load:
    ltr di
    ret
