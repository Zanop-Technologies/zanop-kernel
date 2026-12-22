; Sample freestanding program for the in-kernel linker (nasm, x86-64).
; Prints "hi" through the write syscall and exits.
global _start
extern util_value           ; resolved from util.o by the kernel ld

%define SYS_WRITE 1
%define SYS_EXIT  93

section .rodata
msg: db "hi", 10
msg_len equ $ - msg

section .text
_start:
    ; write(1, msg, msg_len)
    mov rax, SYS_WRITE
    mov rdi, 1
    mov rsi, msg                        ; R_X86_64_64 absolute, patched by ld
    mov rdx, msg_len
    syscall

    ; exit(util_value & 1)  -- proves cross-object relocation worked
    mov rax, SYS_EXIT
    mov rdi, qword util_value   ; absolute R_X86_64_64 relocation, patched by ld
    and rdi, 1
    syscall
