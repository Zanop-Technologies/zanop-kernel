; Tiny ring-3 test programs for the boot self-test (make selftest).
; Position independent: the kernel copies each one to the start of the user
; region and jumps to its first byte. They use Linux x86-64 syscall numbers:
; 1 write, 2 open, 3 close, 39 getpid, 60 exit.
bits 64
default rel

global user_file_start, user_file_end
global user_badptr_start, user_badptr_end
global user_pagefault_start, user_pagefault_end
global user_privileged_start, user_privileged_end
global user_peer_start, user_peer_end
global user_peek_start, user_peek_end
global user_unmapped_start, user_unmapped_end
global user_reader_start, user_reader_end

section .rodata

; ---- opens /user.txt, writes a message, closes it, checks that the syscall
; ---- leaves registers alone and that getpid() is 9000; exits with the number
; ---- of bytes written (30), or 255/254 on failure.
MSG_LEN equ 30

user_file_start:
    mov eax, 2                      ; open("/user.txt", O_WRONLY|O_CREAT, 0644)
    lea rdi, [path]
    mov esi, 0x41
    mov edx, 0x1A4
    syscall
    test rax, rax
    js .fail
    mov r12, rax
    mov r8,  0x1111111111111111
    mov r9,  0x2222222222222222
    mov r10, 0x3333333333333333
    mov rbx, 0x4444444444444444
    mov eax, 1                      ; write(fd, msg, 30)
    mov rdi, r12
    lea rsi, [msg]
    mov edx, MSG_LEN
    syscall
    mov r13, rax
    mov eax, 3                      ; close(fd)
    mov rdi, r12
    syscall
    mov eax, 39                     ; getpid()
    syscall
    cmp eax, 9000
    jne .fail
    mov rcx, 0x1111111111111111
    cmp r8, rcx
    jne .regs
    mov rcx, 0x2222222222222222
    cmp r9, rcx
    jne .regs
    mov rcx, 0x3333333333333333
    cmp r10, rcx
    jne .regs
    mov rcx, 0x4444444444444444
    cmp rbx, rcx
    jne .regs
    mov rdi, r13
    mov eax, 60                     ; exit(bytes written)
    syscall
.fail:
    mov edi, 255
    mov eax, 60
    syscall
.regs:
    mov edi, 254
    mov eax, 60
    syscall
path: db "/user.txt", 0
msg:  db "Hello from ring 3 via SYSCALL", 10
user_file_end:

; ---- passes kernel pointers (and one just below its own region) to write()
; ---- and open(): both must fail with -EFAULT (-14). Exits 14 if so, else 1.
user_badptr_start:
    mov eax, 1                      ; write(1, kernel address, 4)
    mov edi, 1
    mov rsi, 0xFFFFFFFF80100000
    mov edx, 4
    syscall
    cmp rax, -14
    jne .fail
    mov eax, 1                      ; write(1, one byte below this region, 4)
    mov edi, 1
    lea rsi, [user_badptr_start]
    dec rsi
    mov edx, 4
    syscall
    cmp rax, -14
    jne .fail
    mov eax, 2                      ; open(kernel address, O_RDONLY)
    mov rdi, 0xFFFFFFFF80100000
    xor esi, esi
    xor edx, edx
    syscall
    cmp rax, -14
    jne .fail
    mov edi, 14
    mov eax, 60
    syscall
.fail:
    mov edi, 1
    mov eax, 60
    syscall
user_badptr_end:

; ---- reads kernel memory: must raise a page fault (vector 14).
user_pagefault_start:
    mov rax, 0xFFFFFFFF80100000
    mov rax, [rax]
    mov edi, 0                      ; never reached
    mov eax, 60
    syscall
user_pagefault_end:

; ---- executes a privileged instruction: must raise #GP (vector 13).
user_privileged_start:
    hlt
    mov edi, 0                      ; never reached
    mov eax, 60
    syscall
user_privileged_end:

; ---------------------------------------------------------------------------
; The programs below run as scheduled processes, each in its own address space
; (process_test.cpp). The kernel maps them at ELF_LOAD_BASE and gives each a
; page of its own at the same address in every space:
DATA      equ 0x40000410000         ; [0] id  [8] rounds  [16] phase  [24] mmap address  [32] pid
SECRET    equ 0x40000420000         ; mapped in the first peer only
UNMAPPED  equ 0x40000430000         ; mapped nowhere

; ---- maps a page with mmap(), puts its id there, on the stack and in xmm0, and
; ---- checks all three forever: phase 0 without system calls (only the timer
; ---- can interleave it with its peer), phase 1 with getpid() and sched_yield().
; ---- Phase 2 exits 0. A wrong value exits 1.
user_peer_start:
    mov rbx, DATA
    mov r12, [rbx]
    mov eax, 9                      ; mmap(0, 4096, RW, PRIVATE|ANONYMOUS, -1, 0)
    xor edi, edi
    mov esi, 4096
    mov edx, 3
    mov r10d, 0x22
    mov r8, -1
    xor r9d, r9d
    syscall
    cmp rax, 0
    jle .bad
    mov r13, rax
    mov [rbx + 24], rax
    mov [r13], r12
    push r12
    movq xmm0, r12
    mov eax, 39                     ; getpid()
    syscall
    mov r14, rax
    mov [rbx + 32], rax
.loop:
    cmp [r13], r12
    jne .bad
    cmp [rsp], r12
    jne .bad
    movq rax, xmm0
    cmp rax, r12
    jne .bad
    inc qword [rbx + 8]
    cmp qword [rbx + 16], 0
    je .loop
    cmp qword [rbx + 16], 2
    je .done
    mov eax, 39
    syscall
    cmp rax, r14
    jne .bad
    mov eax, 24                     ; sched_yield()
    syscall
    test rax, rax
    jnz .bad
    jmp .loop
.done:
    xor edi, edi
    mov eax, 60
    syscall
.bad:
    mov edi, 1
    mov eax, 60
    syscall
user_peer_end:

; ---- reads the page only the first peer has: must page fault.
user_peek_start:
    mov rax, SECRET
    mov rax, [rax]
    xor edi, edi                    ; never reached
    mov eax, 60
    syscall
user_peek_end:

; ---- write(1, unmapped user address, 4): the kernel faults reading it and must
; ---- end this program, not itself.
user_unmapped_start:
    mov eax, 1
    mov edi, 1
    mov rsi, UNMAPPED
    mov edx, 4
    syscall
    xor edi, edi                    ; never reached
    mov eax, 60
    syscall
user_unmapped_end:

; ---- read(0, stack, 1): nobody types during the self-test, so it stays inside
; ---- the system call until the kernel ends it.
user_reader_start:
    xor eax, eax
    xor edi, edi
    lea rsi, [rsp - 16]
    mov edx, 1
    syscall
    mov edi, 1
    mov eax, 60
    syscall
user_reader_end:
