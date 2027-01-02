#include "process.hpp"
#include "memory/vmem.hpp"
#include "process_vm.hpp"
#include "arch/x86_64/usermode.hpp"
#include "posix/posix.hpp"

extern "C" void zanop_switch_context(uintptr_t* old_rsp_slot, uintptr_t new_rsp);

namespace {

using Process::MAX_PROCESSES;
using Process::KERNEL_STACK_SIZE;
using Process::State;

constexpr uint32_t MSR_FS_BASE = 0xC0000100;
constexpr size_t FPU_STATE_SIZE = 512;

struct alignas(16) FpuState {
    uint8_t bytes[FPU_STATE_SIZE];
};

FpuState initial_fpu_state;

void save_fpu(FpuState& state) {
    __asm__ volatile("fxsave64 (%0)" : : "r"(state.bytes) : "memory");
}

void restore_fpu(const FpuState& state) {
    __asm__ volatile("fxrstor64 (%0)" : : "r"(state.bytes) : "memory");
}

void copy_fpu(FpuState& destination, const FpuState& source) {
    for (size_t i = 0; i < FPU_STATE_SIZE; ++i)
        destination.bytes[i] = source.bytes[i];
}

uint64_t read_fs_base() {
    uint32_t low;
    uint32_t high;
    __asm__ volatile("rdmsr" : "=a"(low), "=d"(high) : "c"(MSR_FS_BASE));
    return (static_cast<uint64_t>(high) << 32) | low;
}

void write_fs_base(uint64_t base) {
    __asm__ volatile("wrmsr" : : "c"(MSR_FS_BASE),
                     "a"(static_cast<uint32_t>(base)),
                     "d"(static_cast<uint32_t>(base >> 32)));
}

struct Slot {
    Process::ProcessInfo info;
    Process::Entry entry;
    int argc;
    const char* const* argv;

    uintptr_t kernel_stack;      // top of this process's kernel stack
    uintptr_t saved_rsp;         // kernel rsp when not running
    uintptr_t address_space;     // physical PML4, 0 = kernel address space
    uint8_t   quantum_left;
    bool      started;
    uint64_t  elf_entry;
    uint64_t  elf_stack_top;
    uint64_t  brk_current;      // program break (0 = not an ELF process)
    uint64_t  fs_base;
    FpuState fpu_state;
    bool fpu_initialized;
};

Slot slots[MAX_PROCESSES] = {};
uint32_t next_pid = 2;
int active = -1;                 // running slot index, -1 = no process running
bool scheduler_ready = false;
constexpr uint8_t QUANTUM_DEFAULT = 4;
int hold_count = 0;

// Masks interrupts for a scope and then puts the caller's flag back. The timer
// must not switch away while the process table is half updated.
struct IrqGuard {
    uint64_t flags;
    IrqGuard() { __asm__ volatile("pushfq; popq %0; cli" : "=r"(flags) : : "memory"); }
    ~IrqGuard() { __asm__ volatile("pushq %0; popfq" : : "r"(flags) : "memory", "cc"); }
};

constexpr uint64_t RFLAGS_IF_OFF = 0x002;
constexpr uint64_t RFLAGS_IF_ON = 0x202;

// Kernel stack for slot 0 (the kernel itself) and one per user process.
// Static: bounded by MAX_PROCESSES, no allocator involvement, and the boot
// image already maps the .bss identity + higher half.
struct alignas(16) ProcStack { uint8_t bytes[KERNEL_STACK_SIZE]; };
ProcStack proc_stacks[MAX_PROCESSES];

void copy_name(char* out, const char* name) {
    size_t i = 0;
    if (name) while (i < 31 && name[i]) { out[i] = name[i]; ++i; }
    out[i] = '\0';
}

int find_pid(uint32_t pid) {
    for (size_t i = 0; i < MAX_PROCESSES; ++i)
        if (slots[i].info.state != State::Empty && slots[i].info.pid == pid)
            return static_cast<int>(i);
    return -1;
}

// Empties a finished process's slot and frees the address space it owned. A
// zombie is never the running slot, so its tables are not the active ones.
void release_slot(Slot& s) {
    if (s.address_space != 0) ProcessVM::destroy(s.address_space);
    s = {};
}

bool runnable(const Slot& s) { return s.info.state == State::Ready; }

// --- process trampoline -----------------------------------------------------

// A fresh process's saved RIP points here. Runs the entry function and
// turns the process into a zombie afterwards; the next schedule() call
// switches away from it permanently.
void process_trampoline() {
    posix::suspend_user_context();   // left over from whoever switched to us
    for (;;) {
        const int index = active;
        Slot& self = slots[index];
        const int status = self.entry(self.argc, self.argv);
        self.info.exit_code = status;
        self.info.state = State::Zombie;
        if (Process::schedule()) continue;  // another process is runnable: switch
        // Nothing else runnable; park this slot as Exited and idle.
        self.info.state = State::Exited;
        for (;;) __asm__ volatile("sti; hlt");
    }
}

// Builds a fresh stack image for a slot. Returns the rsp zanop_switch_context
// will pop the context from.
uintptr_t build_initial_stack(Slot& s) {
    // Layout (high addresses first), matching zanop_switch_context's pops:
    //   saved RIP (trampoline), rflags, rbp, rbx, r12, r13, r14, r15
    uintptr_t rsp = s.kernel_stack;
    auto push = [&rsp](uintptr_t value) {
        rsp -= 8;
        *reinterpret_cast<uintptr_t*>(rsp) = value;
    };
    push(reinterpret_cast<uintptr_t>(&process_trampoline));
    push(RFLAGS_IF_ON);
    push(0); push(0); push(0); push(0); push(0); push(0); // rbp..r15
    return rsp;
}


// --- ELF user process -------------------------------------------------------

// A process created by elf_spawn runs this first, in kernel mode. It drops
// to ring 3 with the ELF entry point and never comes back: exit reaches the
// kernel through the exit() syscall, and faults through the exception path.
// Both paths ultimately set the slot to Zombie and schedule() away.
extern "C" [[noreturn]] void zanop_start_user(uint64_t entry, uint64_t user_rsp);

void user_trampoline() {
    posix::suspend_user_context();
    zanop_start_user(slots[active].elf_entry, slots[active].elf_stack_top);
}

// Builds the initial stack image for a user process: RIP -> user_trampoline.
// Interrupts stay off until its iretq loads the user's flags.
uintptr_t build_user_stack(Slot& s) {
    uintptr_t rsp = s.kernel_stack;
    auto push = [&rsp](uintptr_t value) {
        rsp -= 8;
        *reinterpret_cast<uintptr_t*>(rsp) = value;
    };
    push(reinterpret_cast<uintptr_t>(&user_trampoline));
    push(RFLAGS_IF_OFF);
    push(0); push(0); push(0); push(0); push(0); push(0);
    return rsp;
}

// --- switch -----------------------------------------------------------------

// Switches away from the running slot and into `next`.
void switch_to(int previous, int next_index) {
    Slot& next = slots[next_index];
    if (previous >= 0) {
        slots[previous].fs_base = read_fs_base();
        save_fpu(slots[previous].fpu_state);
        slots[previous].fpu_initialized = true;
    }
    write_fs_base(next.fs_base);
    if (!next.fpu_initialized) {
        copy_fpu(next.fpu_state, initial_fpu_state);
        next.fpu_initialized = true;
    }
    restore_fpu(next.fpu_state);

    // Address space: the kernel slot (0) runs in the boot space; user
    // processes run in their own.
    const uintptr_t target_space = next.address_space;
    const uintptr_t current_space = Memory::VMem::current_address_space();
    if (target_space != 0 && target_space != current_space) {
        Memory::VMem::switch_address_space(target_space);
    } else if (target_space == 0 && previous >= 0 &&
               slots[previous].address_space != 0) {
        // Going back to the kernel from a user process.
        Memory::VMem::switch_address_space(Memory::VMem::kernel_address_space());
    }

    // Interrupts and system calls from ring 3 must land on the next process's
    // own kernel stack. See usermode.cpp.
    Arch::UserMode::set_kernel_stack(next.kernel_stack);

    slots[next_index].info.state = State::Running;
    slots[next_index].quantum_left = QUANTUM_DEFAULT;
    active = next_index;

    next.started = true;
    // The POSIX layer's "who is calling" state is global, and a system call can
    // be switched away from in the middle (sched_yield, console read). Keep it
    // on this stack and put it back when this context resumes.
    const posix::UserContext context = posix::user_context();
    zanop_switch_context(&slots[previous].saved_rsp, next.saved_rsp);
    posix::restore_user_context(context);
}

} // namespace

namespace Process {

void init() {
    if (scheduler_ready) return;
    for (size_t i = 0; i < MAX_PROCESSES; ++i) slots[i] = {};
    const uint32_t default_mxcsr = 0x1F80;
    __asm__ volatile("fninit\n\tldmxcsr %0" : : "m"(default_mxcsr));
    save_fpu(initial_fpu_state);
    next_pid = 2;
    slots[0].info.pid = 1;
    slots[0].info.state = State::Running;
    slots[0].info.priority = 1;
    copy_name(slots[0].info.name, "kernel");
    slots[0].kernel_stack = reinterpret_cast<uintptr_t>(&proc_stacks[0]) +
                            sizeof(proc_stacks[0]);
    slots[0].saved_rsp = slots[0].kernel_stack;
    slots[0].address_space = 0;
    copy_fpu(slots[0].fpu_state, initial_fpu_state);
    slots[0].fpu_initialized = true;
    slots[0].quantum_left = QUANTUM_DEFAULT;
    slots[0].started = true;
    active = 0;
    scheduler_ready = true;
}

int create(const char* name, Entry entry, int argc, const char* const* argv) {
    const IrqGuard guard;
    if (!entry || argc < 0 || (argc > 0 && argv == nullptr)) return -1;
    for (size_t i = 1; i < MAX_PROCESSES; ++i) {
        if (slots[i].info.state != State::Empty &&
            slots[i].info.state != State::Exited &&
            slots[i].info.state != State::Zombie) continue;
        release_slot(slots[i]);
        slots[i].info.pid = next_pid++;
        slots[i].info.state = State::Ready;
        slots[i].info.priority = 1;
        copy_name(slots[i].info.name, name);
        slots[i].entry = entry;
        slots[i].argc = argc;
        slots[i].argv = argv;
        slots[i].kernel_stack = reinterpret_cast<uintptr_t>(&proc_stacks[i]) +
                                sizeof(proc_stacks[i]);
        slots[i].saved_rsp = build_initial_stack(slots[i]);
        slots[i].address_space = 0;
        slots[i].started = false;
        slots[i].quantum_left = QUANTUM_DEFAULT;
        return static_cast<int>(slots[i].info.pid);
    }
    return -1;
}

bool terminate(uint32_t pid, int status) {
    const IrqGuard guard;
    const int index = find_pid(pid);
    if (index <= 0 || slots[index].info.state == State::Exited ||
        slots[index].info.state == State::Zombie) return false;
    slots[index].info.exit_code = status;
    slots[index].info.state = State::Zombie;
    if (index == active) schedule();  // suicide: run someone else
    return true;
}

bool yield() {
    const IrqGuard guard;
    if (!scheduler_ready || active < 0) return false;
    slots[active].quantum_left = 0;
    return schedule();
}

uint32_t current_pid() { return active < 0 ? 0 : slots[active].info.pid; }

void set_quantum(uint32_t pid, uint8_t priority) {
    const int index = find_pid(pid);
    if (index >= 0 && priority > 0) slots[index].info.priority = priority;
}

size_t count() {
    size_t total = 0;
    for (const Slot& slot : slots)
        if (slot.info.state != State::Empty && slot.info.state != State::Exited)
            ++total;
    return total;
}

bool info(size_t index, ProcessInfo& out) {
    for (const Slot& slot : slots) {
        if (slot.info.state == State::Empty) continue;
        if (index-- == 0) { out = slot.info; return true; }
    }
    return false;
}

uintptr_t current_address_space() {
    return active < 0 ? 0 : slots[active].address_space;
}

uint64_t get_fs_base() {
    return read_fs_base();
}

bool set_fs_base(uint64_t base) {
    if (active <= 0 || slots[active].address_space == 0) return false;
    slots[active].fs_base = base;
    write_fs_base(base);
    return true;
}

bool set_address_space(uint32_t pid, uintptr_t pml4_physical) {
    const int index = find_pid(pid);
    if (index < 0) return false;
    slots[index].address_space = pml4_physical;
    return true;
}

bool exited(uint32_t pid, int& out_status) {
    const int index = find_pid(pid);
    if (index < 0) return false;
    if (slots[index].info.state != State::Zombie &&
        slots[index].info.state != State::Exited) return false;
    out_status = slots[index].info.exit_code;
    return true;
}

void reap(uint32_t pid) {
    const IrqGuard guard;
    const int index = find_pid(pid);
    if (index <= 0) return;                    // never reap the kernel slot
    if (slots[index].info.state == State::Zombie ||
        slots[index].info.state == State::Exited) release_slot(slots[index]);
}

void block_current() {
    if (active >= 0 && slots[active].info.state == State::Running) {
        slots[active].info.state = State::Blocked;
    }
}

void unblock(uint32_t pid) {
    const int index = find_pid(pid);
    if (index >= 0 && slots[index].info.state == State::Blocked) {
        slots[index].info.state = State::Ready;
    }
}

// --- preemption -------------------------------------------------------------

void hold_scheduler() { ++hold_count; }
void release_scheduler() { if (hold_count) --hold_count; }

void tick() {
    if (!scheduler_ready || active < 0) return;
    if (hold_count > 0) return;
    Slot& current = slots[active];
    if (current.info.state != State::Running) return;
    if (current.quantum_left > 0) --current.quantum_left;
    if (current.quantum_left == 0) {
        schedule();   // keeps the process Running if nothing else is runnable
    }
}

bool schedule() {
    const IrqGuard guard;
    if (!scheduler_ready) return false;

    // Round-robin with priority: lower number = higher priority. Slots are
    // scanned in pid order; the first runnable one with the lowest
    // priority value wins, so a priority-1 process always preempts
    // priority-2 ones that have been waiting longer.
    const int previous = active;
    int best = -1;
    for (size_t step = 1; step <= MAX_PROCESSES; ++step) {
        const size_t candidate = static_cast<size_t>(previous < 0 ? 0 : previous);
        const size_t index = (candidate + step) % MAX_PROCESSES;
        if (!runnable(slots[index])) continue;
        if (best < 0 || slots[index].info.priority < slots[best].info.priority) {
            best = static_cast<int>(index);
        }
        // Prefer the first found with the best priority (round-robin among
        // equals), so keep scanning only while we have no candidate.
        if (best >= 0 && slots[best].info.priority <= 1) break;
    }
    if (best < 0) return false;
    if (best == previous) {
        // Only runnable process is the running one: refresh its quantum and
        // keep going. switch_to would corrupt saved_rsp on a self-switch.
        slots[best].quantum_left = QUANTUM_DEFAULT;
        return true;
    }
    if (previous >= 0 && slots[previous].info.state == State::Running) {
        slots[previous].info.state = State::Ready;
    }
    switch_to(previous, best);
    return true;
}


int elf_spawn(const char* name, uintptr_t pml4, uint64_t entry,
              uint64_t stack_top, uint64_t brk_base) {
    const IrqGuard guard;
    for (size_t i = 1; i < MAX_PROCESSES; ++i) {
        if (slots[i].info.state != State::Empty &&
            slots[i].info.state != State::Exited &&
            slots[i].info.state != State::Zombie) continue;
        release_slot(slots[i]);
        slots[i].info.pid = next_pid++;
        slots[i].info.state = State::Ready;
        slots[i].info.priority = 1;
        copy_name(slots[i].info.name, name);
        slots[i].entry = nullptr;
        slots[i].argc = 0;
        slots[i].argv = nullptr;
        slots[i].kernel_stack = reinterpret_cast<uintptr_t>(&proc_stacks[i]) +
                                sizeof(proc_stacks[i]);
        slots[i].saved_rsp = build_user_stack(slots[i]);
        slots[i].address_space = pml4;
        slots[i].elf_entry = entry;
        slots[i].elf_stack_top = stack_top;
        slots[i].started = false;
        slots[i].quantum_left = QUANTUM_DEFAULT;
        slots[i].brk_current = brk_base;   // before the child can ever run
        return static_cast<int>(slots[i].info.pid);
    }
    return -1;
}

bool wait_reap(uint32_t pid, int& out_status) {
    const IrqGuard guard;
    const int index = find_pid(pid);
    if (index < 0) return false;
    if (slots[index].info.state != State::Zombie &&
        slots[index].info.state != State::Exited) return false;
    out_status = slots[index].info.exit_code;
    release_slot(slots[index]);
    return true;
}


void exit_current(int status) {
    const int index = active;
    if (index > 0 && slots[index].address_space != 0) {
        slots[index].info.exit_code = status;
        slots[index].info.state = State::Zombie;
        for (;;) {
            schedule();                          // switch to someone else
            __asm__ volatile("sti; hlt; cli");   // nothing runnable yet
        }
    }
    // Kernel-managed (cooperative) process: fall back to the plain mark.
    if (index > 0) terminate(slots[index].info.pid, status);
    for (;;) __asm__ volatile("hlt");
}

bool set_brk_base(uint32_t pid, uint64_t brk_base) {
    const int index = find_pid(pid);
    if (index < 0) return false;
    slots[index].brk_current = brk_base;
    return true;
}

uint64_t process_brk(uintptr_t pml4, uint64_t new_brk) {
    for (size_t i = 0; i < MAX_PROCESSES; ++i) {
        Slot& s = slots[i];
        if (s.info.state == State::Empty || s.address_space != pml4) {
            continue;
        }
        if (new_brk == 0) return s.brk_current;
        const uint64_t result = ProcessVM::brk(
            pml4, s.brk_current, static_cast<uintptr_t>(new_brk));
        if (result != 0) s.brk_current = result;
        return s.brk_current;
    }
    return 0;
}

} // namespace Process
