bits 64
default rel

extern syscall_dispatch
extern syscall_kill_bad_return

section .text

; SYSCALL entry (IA32_LSTAR).
; On entry: IF=0, DF=0, rcx = user RIP, r11 = user RFLAGS, rsp = user RSP.
; IA32_GS_BASE = 0, IA32_KERNEL_GS_BASE = &cpu_local { kernel_rsp, user_rsp_tmp }.
global syscall_entry
syscall_entry:
    swapgs
    mov [gs:8], rsp         ; Save user RSP
    mov rsp, [gs:0]         ; Switch to current thread's guarded kernel stack

    push qword 0x1B         ; User SS (GDT_USER_DATA | 3)
    push qword [gs:8]       ; User RSP
    swapgs                  ; Restore GS_BASE=0 / KERNEL_GS_BASE=&cpu_local immediately

    push r11                ; User RFLAGS
    push qword 0x23         ; User CS (GDT_USER_CODE | 3)
    push rcx                ; User RIP

    push rax                ; Syscall number
    push rbx
    push rdx                ; arg3
    push rsi                ; arg2
    push rdi                ; arg1
    push rbp
    push r8
    push r9
    push r10                ; arg4
    push r12
    push r13
    push r14
    push r15

    ; Total pushed: 18 * 8 = 144 bytes (16-byte aligned before call).
    cld
    sti
    mov rdi, rsp
    call syscall_dispatch
    cli

    pop r15
    pop r14
    pop r13
    pop r12
    pop r10
    pop r9
    pop r8
    pop rbp
    pop rdi
    pop rsi
    pop rdx
    pop rbx
    add rsp, 8              ; Preserve return value in rax

    ; Stack top: [rsp+0]=rip, [rsp+8]=cs, [rsp+16]=rflags, [rsp+24]=user_rsp, [rsp+32]=ss
    mov rcx, [rsp + 0]

    ; Reject non-canonical or kernel-half user RIP before SYSRET.
    mov r11, rcx
    shr r11, 47
    test r11, r11
    jnz .bad_return

    ; Reject non-canonical or kernel-half user RSP before SYSRET.
    mov r11, [rsp + 24]
    shr r11, 47
    test r11, r11
    jnz .bad_return

    ; Sanitize user RFLAGS (keep safe arithmetic flags + force IF=1, bit1=1).
    mov r11, [rsp + 16]
    and r11, 0x0000000000000DD5
    or r11, 0x202

    mov rsp, [rsp + 24]
    o64 sysret

.bad_return:
    sti
    call syscall_kill_bad_return
.halt:
    cli
    hlt
    jmp .halt
