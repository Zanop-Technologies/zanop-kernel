; Context switching for preemptive multitasking.
;
; The switch protocol is register-only, matching what process.cpp builds by
; hand for a fresh process:
;
;   zanop_switch_context(old** rsp_slot, new* rsp)
;     * Saves the current kernel stack top into *old_slot.
;     * Loads `new_rsp` and pops the six callee-saved registers that
;       process.cpp pushed when it built the stack image.
;     * `ret` pops the RIP the image carries, which is either
;         - the process trampoline for a fresh process, or
;         - the instruction after the switch_context call for a preempted
;           one (the natural return address switch_context pushed itself).
;
; The switching CPU stays on kernel stacks the whole time: preemption
; happens inside interrupt handlers, which are already on the target's
; kernel stack (the TSS rsp0 is swapped along with the address space), so
; no ring transition is needed here.
bits 64
default rel

global zanop_switch_context

section .text

; void zanop_switch_context(uint64_t** old_slot, uint64_t* new_rsp)
zanop_switch_context:
    push rbp
    push rbx
    push r12
    push r13
    push r14
    push r15
    mov [rdi], rsp              ; save this context's stack top

    mov rsp, rsi                ; switch stacks
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
    pop rbp
    ; The switch is usually made from inside an interrupt handler, so IF is
    ; clear. A process must run with IF set or it deadlocks waiting for the
    ; next timer tick; a preempted process resumes with the iretq frame that
    ; carries its own flags, so enabling here is harmless for it and vital
    ; for a fresh trampoline.
    sti
    ret                         ; into the new context's saved RIP
