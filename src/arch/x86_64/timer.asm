; IRQ0 (vector 32) stub for the PIT timer.
;
; The CPU has already pushed SS/RSP/RFLAGS/CS/RIP when this runs. We push the
; rest of the register set, call Arch::Timer::on_tick() (which may switch
; processes: the interrupted context's rsp is what switch_context saves), and
; restore.
bits 64
default rel

global zanop_timer_stub

extern zanop_timer_dispatch

section .text

zanop_timer_stub:
    push rax
    push rbx
    push rcx
    push rdx
    push rsi
    push rdi
    push rbp
    push r8
    push r9
    push r10
    push r11
    push r12
    push r13
    push r14
    push r15
    cld                         ; the interrupted program may have set DF
    call zanop_timer_dispatch   ; may switch: if it does, the new context's
                                ; saved_rsp is this same rsp and we resume here
    pop r15
    pop r14
    pop r13
    pop r12
    pop r11
    pop r10
    pop r9
    pop r8
    pop rbp
    pop rdi
    pop rsi
    pop rdx
    pop rcx
    pop rbx
    pop rax
    iretq
