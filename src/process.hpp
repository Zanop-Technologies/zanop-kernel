#ifndef PROCESS_PROCESS_HPP
#define PROCESS_PROCESS_HPP
#include "types.hpp"

namespace Process {

constexpr size_t MAX_PROCESSES = 16;
// Kernel stack per process, for its system calls and interrupt frames.
constexpr size_t KERNEL_STACK_SIZE = 32768;

using Entry = int (*)(int argc, const char* const* argv);

enum class State : uint8_t { Empty, Ready, Running, Blocked, Exited, Zombie };

struct ProcessInfo {
    uint32_t pid;
    State state;
    int exit_code;
    uint8_t priority;   // 1 = lowest
    char name[32];
};

void init();
int create(const char* name, Entry entry, int argc = 0, const char* const* argv = nullptr);
bool terminate(uint32_t pid, int status = 0);
bool yield();

// Preemptive scheduling:
// tick() is called from the timer interrupt (PIT IRQ0) and switches to the
// next runnable process when the current one has used its quantum.
void tick();

uint32_t current_pid();
void set_quantum(uint32_t pid, uint8_t priority);
size_t count();
bool info(size_t index, ProcessInfo& out);

// Address-space handle of the current process (physical PML4), 0 = kernel.
uintptr_t current_address_space();

// Per-process x86-64 FS base used by libc thread-local storage.
uint64_t get_fs_base();
bool set_fs_base(uint64_t base);

// Sets the address space of a process slot (used by the ELF loader/exec).
bool set_address_space(uint32_t pid, uintptr_t pml4_physical);

// Process state for the wait() syscall.
bool exited(uint32_t pid, int& out_status);   // true if it finished
void reap(uint32_t pid);                      // free the slot after wait()

// Marks the current process runnable again and picks another (block/unblock
// for the console read path).
void block_current();
void unblock(uint32_t pid);

// true when the scheduler has picked a user process to run (idle otherwise).
bool schedule();

// --- ELF process creation ----------------------------------------------------

// Result of elf_spawn.
struct ElfSpawn {
    int  pid;            // -1 on failure
    int  slot;           // scheduler slot index
};

// Creates a process whose entry is the trampoline for an ELF image loaded by
// ProcessVM::load_elf(). `stack_top` is the initial rsp; the process runs in
// ring 3 in the address space `pml4` once the scheduler first switches to it.
// `name` is copied into the process table. On success the process owns `pml4`:
// it is destroyed when the process is reaped.
int elf_spawn(const char* name, uintptr_t pml4, uint64_t entry,
              uint64_t stack_top, uint64_t brk_base);

// Wait helper for the wait4() syscall: if `pid` has finished, stores its exit
// status, frees its slot and address space, and returns true.
bool wait_reap(uint32_t pid, int& out_status);

// Brief scheduler hold for non-reentrant kernel sections (ELF load): while
// held, tick() ignores the quantum and nothing switches.
void hold_scheduler();
void release_scheduler();

// exit() path for scheduler-managed processes: marks the current slot
// zombie with `status`, then switches to another process. Does not return.
[[noreturn]] void exit_current(int status);

// Records a process's initial program break (called by exec after load).
bool set_brk_base(uint32_t pid, uint64_t brk_base);

// Program break for the process owning `pml4`. Passing new_brk == 0 queries.
// Returns the (possibly new) break, or 0 on failure/out of range.
uint64_t process_brk(uintptr_t pml4, uint64_t new_brk);

} // namespace Process
#endif
