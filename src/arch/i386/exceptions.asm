global i386_exception_stubs
extern i386_exception_handler

section .rodata
align 4
i386_exception_stubs:
    dd i386_exception_stub_0
    dd i386_exception_stub_1
    dd i386_exception_stub_2
    dd i386_exception_stub_3
    dd i386_exception_stub_4
    dd i386_exception_stub_5
    dd i386_exception_stub_6
    dd i386_exception_stub_7
    dd i386_exception_stub_8
    dd i386_exception_stub_9
    dd i386_exception_stub_10
    dd i386_exception_stub_11
    dd i386_exception_stub_12
    dd i386_exception_stub_13
    dd i386_exception_stub_14
    dd i386_exception_stub_15
    dd i386_exception_stub_16
    dd i386_exception_stub_17
    dd i386_exception_stub_18
    dd i386_exception_stub_19
    dd i386_exception_stub_20
    dd i386_exception_stub_21
    dd i386_exception_stub_22
    dd i386_exception_stub_23
    dd i386_exception_stub_24
    dd i386_exception_stub_25
    dd i386_exception_stub_26
    dd i386_exception_stub_27
    dd i386_exception_stub_28
    dd i386_exception_stub_29
    dd i386_exception_stub_30
    dd i386_exception_stub_31

section .text
bits 32

; Each stub pushes its vector number plus a flag telling the common handler
; whether the CPU also pushed an error code (exceptions 8, 10, 11, 12, 13,
; 14, 17, 21, 29 and 30). The common handler removes that error code before
; returning, so a plain iret returns to the interrupted code.
%macro EXCEPTION_STUB 2
i386_exception_stub_%1:
    push dword %1
    push dword %2
    jmp i386_exception_common
%endmacro

EXCEPTION_STUB 0,  0
EXCEPTION_STUB 1,  0
EXCEPTION_STUB 2,  0
EXCEPTION_STUB 3,  0
EXCEPTION_STUB 4,  0
EXCEPTION_STUB 5,  0
EXCEPTION_STUB 6,  0
EXCEPTION_STUB 7,  0
EXCEPTION_STUB 8,  1
EXCEPTION_STUB 9,  0
EXCEPTION_STUB 10, 1
EXCEPTION_STUB 11, 1
EXCEPTION_STUB 12, 1
EXCEPTION_STUB 13, 1
EXCEPTION_STUB 14, 1
EXCEPTION_STUB 15, 0
EXCEPTION_STUB 16, 0
EXCEPTION_STUB 17, 1
EXCEPTION_STUB 18, 0
EXCEPTION_STUB 19, 0
EXCEPTION_STUB 20, 0
EXCEPTION_STUB 21, 1
EXCEPTION_STUB 22, 0
EXCEPTION_STUB 23, 0
EXCEPTION_STUB 24, 0
EXCEPTION_STUB 25, 0
EXCEPTION_STUB 26, 0
EXCEPTION_STUB 27, 0
EXCEPTION_STUB 28, 0
EXCEPTION_STUB 29, 1
EXCEPTION_STUB 30, 1
EXCEPTION_STUB 31, 0

; Stack on entry:
;   [esp]   = has_error (1 when the CPU pushed an error code)
;   [esp+4] = vector
;   [esp+8] = error code (only when has_error), then EIP, CS, EFLAGS
i386_exception_common:
    pushad
    cld
    mov eax, [esp + 36]        ; vector
    push eax
    call i386_exception_handler
    add esp, 4
    popad
    ; Drop has_error and vector, then re-enter the CPU frame.
    mov eax, [esp]             ; has_error
    add esp, 8
    test eax, eax
    jz .no_error_code
    add esp, 4                 ; discard CPU-pushed error code
.no_error_code:
    iretd

section .note.GNU-stack noalloc noexec nowrite progbits
