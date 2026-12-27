global i386_timer_interrupt
extern i386_timer_irq

section .text
bits 32
i386_timer_interrupt:
    pushad
    cld
    ; The compiler expects a 16-byte aligned stack at the call site. Save the
    ; original esp, align down, and restore it afterwards.
    mov eax, esp
    and esp, 0xfffffff0
    push eax
    sub esp, 12
    call i386_timer_irq
    add esp, 12
    pop esp
    popad
    iretd

section .note.GNU-stack noalloc noexec nowrite progbits
