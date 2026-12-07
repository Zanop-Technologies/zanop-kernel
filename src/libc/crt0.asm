; C runtime entry for Zanop user programs.
;
; The kernel's ELF loader (src/process_vm.cpp) builds the initial stack in
; the Linux x86-64 process-start ABI:
;
;   [rsp]      argc
;   [rsp+8]    argv[0]
;   ...        argv[argc-1]
;   NULL
;   envp[0..]  NULL
;   auxv...
;
; _start reads that layout, zeroes .bss, aligns the stack, calls main, and
; exits with its return value.
bits 64
default rel

global _start
extern main
extern zanop_libc_exit

section .text

_start:
    ; rsp points at argc. Clear the frame pointer chain.
    xor ebp, ebp

    ; argc in rdi, argv in rsi, envp in rdx.
    mov rdi, [rsp]
    lea rsi, [rsp + 8]
    lea rax, [rsp + 8]
    lea rcx, [rax + rdi*8 + 8]      ; envp = argv + argc + 1 (NULL slot)
    mov rdx, rcx

    and rsp, -16                    ; align for the ABI

    call main

    ; exit(main(...))
    mov rdi, rax
    call zanop_libc_exit
    ; exit does not return.

; exit() stub reachable from assembly (crt0 calls it directly).
zanop_libc_exit:
    mov eax, 60                     ; SYS_exit
    syscall
    ; The kernel never returns from exit; park if it somehow does.
.hang:
    hlt
    jmp .hang
