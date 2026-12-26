global i386_timer_interrupt
extern i386_timer_irq

section .text
bits 32
i386_timer_interrupt:
    pushad
    cld
    mov eax, esp
    and esp, 0xfffffff0
    sub esp, 12
    push eax
    call i386_timer_irq
    add esp, 16
    mov esp, [esp - 16]
    popad
    iretd

section .note.GNU-stack noalloc noexec nowrite progbits
