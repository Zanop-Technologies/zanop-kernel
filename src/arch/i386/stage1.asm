global _start
extern i386_stage1_main

section .multiboot
align 8
multiboot_header:
    dd 0xe85250d6
    dd 0
    dd multiboot_header_end - multiboot_header
    dd -(0xe85250d6 + (multiboot_header_end - multiboot_header))
    dw 0
    dw 0
    dd 8
multiboot_header_end:

section .text
bits 32
_start:
    cli
    cld
    mov esp, stage1_stack_top
    xor ebp, ebp
    push ebx
    push eax
    call i386_stage1_main
.halt:
    hlt
    jmp .halt

section .bss.stack nobits
align 16
stage1_stack_bottom:
    resb 16384
stage1_stack_top:

section .note.GNU-stack noalloc noexec nowrite progbits
