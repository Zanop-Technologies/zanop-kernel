global _start
extern kernel_main
global isr33
global isr44
global isr43
extern keyboard_interrupt_handler
extern mouse_interrupt_handler
extern e1000_interrupt_handler

section .multiboot
align 8
multiboot_header:
    dd 0xe85250d6
    dd 0
    dd multiboot_header_end - multiboot_header
    dd -(0xe85250d6 + (multiboot_header_end - multiboot_header))
%ifndef ZANOP_NO_GUI
    ; Ask GRUB for a linear framebuffer (any size). The server build has no
    ; compositor and draws only into VGA text memory (0xB8000), which is
    ; invisible once GRUB has switched the display to a graphics mode, so it
    ; must not request one.
    dw 5
    dw 1
    dd 20
    dd 0
    dd 0
    dd 32
    align 8
%endif
    dw 0
    dw 0
    dd 8
multiboot_header_end:

section .boot
bits 32
_start:
    mov esp, stack_top
    mov edi, ebx
    call check_multiboot
    call check_cpuid
    call check_long_mode
    call setup_page_tables
    call enable_paging
    lgdt [gdt64.pointer]
    jmp gdt64.code_segment:long_mode_start

check_multiboot:
    cmp eax, 0x36d76289
    jne .no_multiboot
    ret
.no_multiboot:
    mov al, "0"
    jmp error

check_cpuid:
    pushfd
    pop eax
    mov ecx, eax
    xor eax, 1 << 21
    push eax
    popfd
    pushfd
    pop eax
    push ecx
    popfd
    cmp eax, ecx
    je .no_cpuid
    ret
.no_cpuid:
    mov al, "1"
    jmp error

check_long_mode:
    mov eax, 0x80000000
    cpuid
    cmp eax, 0x80000001
    jb .no_long_mode
    mov eax, 0x80000001
    cpuid
    test edx, 1 << 29
    jz .no_long_mode
    ret
.no_long_mode:
    mov al, "2"
    jmp error

setup_page_tables:
    push edi
    mov edi, page_table_l4
    xor eax, eax
    mov ecx, 6144
    rep stosd
    pop edi

    mov eax, page_table_l3
    or eax, 0b11
    mov [page_table_l4], eax
    mov [page_table_l4 + 511 * 8], eax
    xor ecx, ecx
.map_l3:
    mov eax, page_table_l2
    mov edx, ecx
    shl edx, 12
    add eax, edx
    or eax, 0b11
    mov [page_table_l3 + ecx * 8], eax
    inc ecx
    cmp ecx, 4
    jne .map_l3

    mov eax, page_table_l2
    or eax, 0b11
    mov [page_table_l3 + 510 * 8], eax

    mov eax, page_table_l2_17
    or eax, 0b11
    mov [page_table_l3 + 17 * 8], eax
    xor ecx, ecx
.map_17:
    mov eax, 0x200000
    mul ecx
    add eax, 0x10000000
    or eax, 0b10000011
    mov [page_table_l2_17 + ecx * 8], eax
    inc ecx
    cmp ecx, 128
    jne .map_17
    xor ecx, ecx
.loop:
    mov eax, 0x200000
    mul ecx
    or eax, 0b10000011
    mov ebx, ecx
    shr ebx, 9
    shl ebx, 12
    add ebx, page_table_l2
    mov esi, ecx
    and esi, 511
    mov [ebx + esi * 8], eax
    inc ecx
    cmp ecx, 2048
    jne .loop
    ret

enable_paging:
    mov eax, page_table_l4
    mov cr3, eax
    mov eax, cr4
    or eax, (1 << 5) | (1 << 9) | (1 << 10)
    mov cr4, eax
    mov ecx, 0xC0000080
    rdmsr
    or eax, 1 << 8
    wrmsr
    mov eax, cr0
    and eax, ~((1 << 2) | (1 << 3))
    or eax, (1 << 1) | (1 << 5) | (1 << 31)
    mov cr0, eax
    fninit
    ret

error:
    mov dword [0xb8000], 0x4f524f45
    mov dword [0xb8004], 0x4f3a4f52
    mov dword [0xb8008], 0x4f204f20
    mov byte [0xb800a], al
    hlt

bits 64
long_mode_start:
    mov ax, gdt64.data_segment
    mov ss, ax
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    call kernel_main
    hlt

isr33:
    push rax
    push rcx
    push rdx
    push rsi
    push rdi
    push r8
    push r9
    push r10
    push r11
    cld
    call keyboard_interrupt_handler
    pop r11
    pop r10
    pop r9
    pop r8
    pop rdi
    pop rsi
    pop rdx
    pop rcx
    pop rax
    iretq

isr43:
    push rax
    push rcx
    push rdx
    push rsi
    push rdi
    push r8
    push r9
    push r10
    push r11
    cld
    call e1000_interrupt_handler
    pop r11
    pop r10
    pop r9
    pop r8
    pop rdi
    pop rsi
    pop rdx
    pop rcx
    pop rax
    iretq

isr44:
    push rax
    push rcx
    push rdx
    push rsi
    push rdi
    push r8
    push r9
    push r10
    push r11
    cld
    call mouse_interrupt_handler
    pop r11
    pop r10
    pop r9
    pop r8
    pop rdi
    pop rsi
    pop rdx
    pop rcx
    pop rax
    iretq

section .bss.boot nobits
align 4096
page_table_l4: resb 4096
page_table_l3: resb 4096
page_table_l2: resb 16384
page_table_l2_17: resb 4096
align 16
stack_bottom: resb 16384
stack_top:

section .boot
align 8
gdt64:
    dq 0
.code_segment: equ $ - gdt64
    dq (1 << 43) | (1 << 44) | (1 << 47) | (1 << 53)
.data_segment: equ $ - gdt64
    dq (1 << 41) | (1 << 44) | (1 << 47)
.pointer:
    dw $ - gdt64 - 1
    dq gdt64
