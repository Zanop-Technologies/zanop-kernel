# Preemptive Multitasking, Address Spaces, ELF and libc

**Last Updated:** December 8, 2026

**Author:** John Adman

## Preemptive multitasking

**Scheduler:** round-robin with static priorities
(`src/process.cpp`). Every process owns a 16 KiB kernel stack
(`proc_stacks[]`, one per slot); a context switch saves the interrupted
kernel rsp and loads the target's (`src/scheduler.asm`,
`zanop_switch_context`). The trampoline a fresh process returns into runs
the entry function and turns the slot into a zombie afterwards.

**Preemption clock:** the PIT channel 0 runs at 250 Hz and IRQ0 lands on
vector 32 (`src/arch/x86_64/timer.{hpp,cpp,asm}`). Each tick decrements the
running process's quantum (4 ticks ≈ 16 ms); when it expires the scheduler
picks the runnable slot with the best priority. Self-switches are avoided —
switching to the already-running process would corrupt its saved rsp — and
the scheduler hold (`Process::hold_scheduler()`) shields the ELF loader,
which swaps CR3 and cannot be preempted mid-load.

**EOI before scheduling:** `Timer::on_tick()` acknowledges IRQ0 _before_
calling into the scheduler. If a tick ends in a context switch, the
interrupted handler's frame below the saved rsp never unwinds, so a trailing
EOI would never execute and the PIC would stop delivering IRQ0 entirely.

## Per-process virtual memory

`src/memory/vmem.{hpp,cpp}` implements independent address spaces:

- **User VAs live in L4 slot 8** (`USER_L4_INDEX`, base 0x40000000000) —
  the boot page tables never use that slot (0 = supervisor identity map
  with 2 MiB huge pages, 510/511 = kernel heap/higher half), so per-process
  4 KiB pages never collide with shared kernel mappings.
- `create_address_space()` clones the kernel PML4: the three kernel slots
  are shared (kernel code/heap are identical for every process), user
  slots are deep-copied.
- Page-table pages and user data pages come from dedicated static pools
  (128 KiB of tables, 1 MiB of user pages), so table lifetime is independent
  of the kernel allocator.
- Kernel-image VAs convert to physical with `va2phys()`
  (higher-half VA − `KERNEL_VMA`); walking tables uses `phys_ptr()`.

`src/process_vm.{hpp,cpp}` fills the address space: ELF `PT_LOAD` mapping,
the process-start stack, and the program break. Segment data is copied
through **physical** addresses (identity map) — the loader never swaps CR3.

## ELF loader

`ProcessVM::load_elf()` validates the ELF64 header (class/machine/type,
program header bounds), maps each `PT_LOAD` segment at its `p_vaddr` with
`PF_W` → writable pages, and zero-fills `p_memsz > p_filesz` (.bss). It
rejects segments outside the user slot. The initial stack is laid out in
the Linux x86-64 process-start ABI:

```
[rsp]      argc
[rsp+8]    argv[0] .. argv[argc-1], NULL
           envp[0..], NULL
           auxv (AT_PAGESZ, AT_NULL)
```

Stack pushes never straddle a page boundary (`translate_in()` only sees the
first page of a straddling write).

`execve` (`src/posix/kernel_backend.cpp k_exec`) reads the image through
the FS backend, creates the address space, loads it, spawns the process and
records its break base **before** the child can ever run (the scheduler may
pick it on the very next tick).

## User-space libc

`src/libc/` is the ring-3 side of the ABI, built with `-nostdlib`:

- `crt0.asm` — `_start`: reads argc/argv/envp off the stack, calls `main`,
  exits with its return value.
- `libc.cpp` — reusable `malloc/free/calloc/realloc`, `sbrk`, common
  memory/string and conversion functions, errno-aware wrappers for supported
  file/process syscalls.
- `stdio.cpp` — `printf`/`dprintf` and bounded `snprintf` formatting for
  integer, pointer, character and string conversions; `puts/putchar/getchar`.
- `sample_hello.cpp` — `make user-programs` builds `user-programs/hello`,
  linked at `USER_BASE` by `src/user_link.ld`.

Syscall numbers match `src/posix/posix_types.hpp` (Linux x86-64 ABI), so
the kernel dispatch is shared between ring 0 callers and ring 3 programs.

## exit() and zombies

`exit()` from a scheduler-managed process goes
`syscall → Process::exit_current()` — the slot becomes a zombie and the
scheduler switches away immediately; it never returns into the dying
process's address space. `wait4()` reaps zombies (`Process::wait_reap`).
The old `UserMode::run()` exit path is kept for the cooperative
`Entry`-based processes the selftest exercises.

## Status

`make selftest` runs `posix::process_test()` (`src/posix/process_test.cpp`)
at boot: 16 checks — preemption slices for two spinning workers, wait/exit,
address-space creation, ELF mapping, argv/auxv delivery, ring-3 `getpid`,
`brk`/`malloc`, string functions — all passing under QEMU (serial console).

The sample program also checks allocator reuse, memory/string operations,
formatting/truncation, and syscall `errno` translation. The libc is not a full
ISO C/POSIX implementation: it currently lacks floating-point formatting,
`FILE` streams/buffering, locales, and many standard/POSIX interfaces.
