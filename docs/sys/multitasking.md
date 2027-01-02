# Preemptive Multitasking, Address Spaces, ELF and libc

**Last Updated:** December 8, 2026

**Author:** John Adman

## Preemptive multitasking

**Scheduler:** round-robin with static priorities
(`src/process.cpp`). Every process owns a 32 KiB kernel stack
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

### Switching in the middle of a system call

A process can be switched away from inside a system call: `sched_yield`, or a
console read waiting for input. So every switch moves, with the process:

- the stack for `SYSCALL` and for interrupts from ring 3 (TSS `rsp0`), which is
  the process's own kernel stack;
- the POSIX layer's record of the calling program, which pointer checks use;
- `RFLAGS`, so a context resumes with interrupts on or off as it left them.

Functions that change the process table run with interrupts masked.

Limit: the kernel shell (process 1) is preemptible while it uses the filesystem
and the heap, which have no locks. `run` waits for its program, so this only
matters for processes a program leaves behind when it exits.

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

### Isolation

A program reaches only its own pages: the kernel's mappings are supervisor-only.
Using an address it has not mapped ends it with status 128 + 14, whether it
dereferences it or passes it to a system call, and the other processes carry on.

## ELF loader

`ProcessVM::load_elf()` loads static `ET_EXEC` ELF64 images for x86-64. It
validates all headers before mapping anything: class, machine and type, the
program header table, each `PT_LOAD`'s file and memory range, and that the
entry point lies in an executable segment. Segments must lie in the user image
region, 32 MiB from `0x40000400000`, so programs are linked with
`src/user_link.ld`; an executable linked at the usual `0x400000` is refused
(the kernel's identity map occupies that address).

Every page a segment touches is mapped with the protection its `p_flags` ask
for: writable only with `PF_W`, and no-execute without `PF_X` when the CPU
supports it (`VMem::enable_noexec()`). A page shared by two segments gets the
union of both. Memory past `p_filesz` (.bss) is zero. The stack is 256 KiB,
mapped up front and not executable.

The initial stack follows the Linux x86-64 process-start ABI, with `rsp`
16-byte aligned:

```
[rsp]      argc
[rsp+8]    argv[0] .. argv[argc-1], NULL
           envp[0..], NULL
           auxv: AT_PHDR, AT_PHENT, AT_PHNUM, AT_PAGESZ, AT_BASE, AT_FLAGS,
                 AT_ENTRY, AT_UID, AT_EUID, AT_GID, AT_EGID, AT_SECURE,
                 AT_RANDOM, AT_EXECFN, AT_NULL
           the AT_RANDOM bytes and the strings
```

Arguments and environment together may take up to 64 KiB.

`execve` (`src/posix/kernel_backend.cpp k_exec`) reads the image through
the FS backend, creates the address space, loads it, spawns the process and
records its break base **before** the child can ever run. It differs from
POSIX: it starts a new process and returns its pid instead of replacing the
caller. `wait4` from the kernel sleeps until that process ends; from ring 3 it
does not block yet and returns `ECHILD` while the child still runs.

`make test-elf` tests the loader on the host over simulated page tables.

### Running a program from the shell

`run <program> [args...]` (`src/tools/tools_shell.cpp`) starts an executable
from the root filesystem, waits for it and reports a non-zero exit status. A
CPU exception ends the program with status 128 + the vector. The program gets
`HOME`, `PATH` and `PWD`; its own working directory is `/`. There is no way to
interrupt a running program from the keyboard yet.

To try it, build the samples with `make user-programs` and copy
`user-programs/hello` onto the disk image from the host, for example on a FAT
volume at sector 1:

```
mcopy -i disk.img@@512 user-programs/hello ::
```

then type `run /hello` in the shell.

## User-space libc

`third_party/musl/` supplies musl v1.2.6. `make musl-libc` builds the static
x86-64 C library. `make libcxx-libc` builds static libc++ 19.1.7, libc++abi,
and libunwind against musl's headers. `make user-programs` links the C17 and
C++17 smoke programs with the corresponding runtime archives at the user ELF
base. The pinned source archives are local, so no LLVM clone or network
fetch is needed; CMake and Ninja are build prerequisites. The C++ runtime
has exceptions and RTTI enabled; thread support and the
time-zone database remain disabled because the kernel does not yet provide
those services. The linker script includes the ELF/program headers in a
loadable segment, preserves TLS, exception unwind data, and init/fini arrays,
and emits the program headers consumed by musl's auxv setup.

The initial stack includes `AT_PHDR`, `AT_PHENT`, `AT_PHNUM`, `AT_PAGESZ`,
`AT_RANDOM`, and the standard identity/entry values. Musl's `arch_prctl`
initializes the thread pointer; the scheduler saves/restores each process's
FS base and FPU/SSE state. User anonymous `mmap`/`munmap` backs musl's
mallocng allocator. These services allow static C17 and C++17 programs to use musl and libc++;
dynamic linking, threads, and several POSIX kernel services are still absent.

## exit() and zombies

`exit()` from a scheduler-managed process goes
`syscall → Process::exit_current()` — the slot becomes a zombie and the
scheduler switches away immediately; it never returns into the dying
process's address space. `wait4()` reaps zombies (`Process::wait_reap`), which
also frees their address space.
The old `UserMode::run()` exit path is kept for the cooperative
`Entry`-based processes the selftest exercises.

## Status

`make selftest` exercises scheduler/ELF/POSIX behavior, the `run` command and
ring-3 programs running side by side (preemption, `mmap`, private memory), and
`make user-programs` builds the musl-linked C17 smoke executable and the
libc++-linked C++17 smoke executable. The C++ sample exercises containers,
algorithms, streams, RTTI, and exception handling.
