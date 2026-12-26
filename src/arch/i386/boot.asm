global _start
extern i386_kernel_main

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
    mov esi, eax
    mov edi, ebx
    lgdt [gdt_pointer]
    jmp 0x08:.load_segments

.load_segments:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    mov esp, kernel_stack_top
    xor ebp, ebp
    push edi
    push esi
    call i386_kernel_main

.halt:
    cli
    hlt
    jmp .halt

section .rodata
align 8
gdt:
    dq 0
    dq 0x00cf9a000000ffff
    dq 0x00cf92000000ffff
gdt_end:
gdt_pointer:
    dw gdt_end - gdt - 1
    dd gdt

section .bss.stack nobits
align 16
kernel_stack_bottom:
    resb 16384
kernel_stack_top:

section .note.GNU-stack noalloc noexec nowrite progbits
