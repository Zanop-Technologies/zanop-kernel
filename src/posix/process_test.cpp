// Boot-time smoke test for preemptive multitasking, per-process address
// spaces, the ELF loader and the user libc.
//
// Built only by `make selftest` (ZANOP_SELFTEST=1); reports on COM1.
//
//   1. spawns two kernel-scheduler processes (entry functions) and lets the
//      PIT preempt them: each counts its own slices,
//   2. runs the embedded C and C++ ELF samples in ring 3 through the exec
//      path: fresh address spaces, PT_LOAD mapping, argv/envp/auxv stacks,
//      and runtime output must arrive on the console with their pids,
//   3. writes those samples to the root filesystem and starts them with the
//      shell's `run` command.
#include "selftest.hpp"
#include "../process.hpp"
#include "../process_vm.hpp"
#include "../arch/x86_64/usermode.hpp"
#include "../arch/x86_64/timer.hpp"
#include "../drivers/serial.hpp"
#include "../fs/fs.hpp"
#include "../tools/tools_shell.hpp"

extern "C" {
extern const uint8_t hello_elf_start[], hello_elf_end[];
extern const uint8_t cpp_hello_elf_start[], cpp_hello_elf_end[];
}

namespace posix {
namespace {

int failures = 0;
int passes = 0;

void out(const char* s) { serial::write_string(s); }

void num(long long v) {
    char digits[24];
    int n = 0;
    const bool negative = v < 0;
    unsigned long long u = negative ? 0ull - static_cast<unsigned long long>(v)
                                    : static_cast<unsigned long long>(v);
    do { digits[n++] = static_cast<char>('0' + u % 10); u /= 10; } while (u);
    if (negative) serial::write('-');
    while (n) serial::write(digits[--n]);
}

void check(const char* what, long long got, long long want) {
    const bool ok = got == want;
    out(ok ? "PASS " : "FAIL ");
    out(what);
    out(" = ");
    num(got);
    if (!ok) { out(" (wanted "); num(want); out(")"); ++failures; }
    else ++passes;
    out("\r\n");
}

// --- scheduler processes -----------------------------------------------------

volatile int counter_a = 0;
volatile int counter_b = 0;
volatile bool stop_counters = false;

int worker_a(int, const char* const*) {
    while (!stop_counters) ++counter_a;
    return 0;
}

int worker_b(int, const char* const*) {
    while (!stop_counters) ++counter_b;
    return 0;
}

void scheduler_tests() {
    out("-- scheduler (preemptive) --\r\n");
    const int a = Process::create("worker-a", worker_a);
    const int b = Process::create("worker-b", worker_b);
    check("created worker-a", a > 1, 1);
    check("created worker-b", b > a, 1);

    // Both spin-count while the timer preempts between them and the idle
    // kernel slot. Give them a bounded number of ticks; break early once
    // both got slices.
    const uint64_t deadline = Arch::Timer::ticks() + 2000;
    while (Arch::Timer::ticks() < deadline) {
        __asm__ volatile("hlt");
        if (counter_a > 0 && counter_b > 0) break;
    }
    stop_counters = true;
    check("preemption gave worker-a slices", counter_a > 0, 1);
    check("preemption gave worker-b slices", counter_b > 0, 1);
    out("   slices: a=");
    num(counter_a);
    out(" b=");
    num(counter_b);
    out("\r\n");

    // wait for both to be reaped by the scheduler loop.
    for (int i = 0; i < 1000000; ++i) {
        int sa = 0, sb = 0;
        const bool da = Process::exited(static_cast<uint32_t>(a), sa);
        const bool db = Process::exited(static_cast<uint32_t>(b), sb);
        if (da && db) break;
        __asm__ volatile("hlt");
    }
    int sa = 0, sb = 0;
    check("worker-a exited", Process::exited(static_cast<uint32_t>(a), sa), 1);
    check("worker-b exited", Process::exited(static_cast<uint32_t>(b), sb), 1);
    check("worker-a exit code", sa, 0);
    check("worker-b exit code", sb, 0);
}

// --- ELF loader --------------------------------------------------------------

void elf_tests() {
    out("-- ELF loader / ring-3 libc --\r\n");
    const uintptr_t pml4 = Memory::VMem::create_address_space();
    check("child address space created", pml4 != 0, 1);
    if (pml4 == 0) return;

    const char* argv[] = {"hello", "arg-one", "arg-two", nullptr};
    const ProcessVM::LoadResult r = ProcessVM::load_elf(
        pml4, hello_elf_start, static_cast<size_t>(hello_elf_end - hello_elf_start),
        argv, nullptr);
    check("ELF parsed and mapped", r.ok, 1);
    check("entry inside user region",
          r.entry >= ProcessVM::ELF_LOAD_BASE && r.entry < ProcessVM::STACK_TOP, 1);
    check("brk above image", r.brk_base > ProcessVM::ELF_LOAD_BASE, 1);
    check("stack top below STACK_TOP", r.stack_top < ProcessVM::STACK_TOP, 1);

    const int pid = Process::elf_spawn("hello", pml4, r.entry, r.stack_top,
                                       r.brk_base);
    check("elf_spawn returned a pid", pid > 1, 1);

    // The child prints its argv and pid itself; give it time to run. It
    // exits with status 0 on success.
    int status = -1;
    const uint64_t deadline = Arch::Timer::ticks() + 3000;
    while (Arch::Timer::ticks() < deadline) {
        if (Process::exited(static_cast<uint32_t>(pid), status)) break;
        __asm__ volatile("hlt");
    }
    // Reaping also frees the address space.
    check("hello exited", Process::wait_reap(static_cast<uint32_t>(pid), status), 1);
    check("hello exit code (0 = all libc checks passed)", status, 0);

    const uintptr_t cpp_pml4 = Memory::VMem::create_address_space();
    check("C++ child address space created", cpp_pml4 != 0, 1);
    if (cpp_pml4 == 0) return;

    const char* cpp_argv[] = {"cpp-hello", nullptr};
    const ProcessVM::LoadResult cpp = ProcessVM::load_elf(
        cpp_pml4, cpp_hello_elf_start,
        static_cast<size_t>(cpp_hello_elf_end - cpp_hello_elf_start),
        cpp_argv, nullptr);
    check("C++ ELF parsed and mapped", cpp.ok, 1);
    if (!cpp.ok) {
        Memory::VMem::destroy_address_space(cpp_pml4);
        return;
    }

    const int cpp_pid = Process::elf_spawn("cpp-hello", cpp_pml4, cpp.entry,
                                            cpp.stack_top, cpp.brk_base);
    check("C++ elf_spawn returned a pid", cpp_pid > 1, 1);
    if (cpp_pid <= 1) {
        Memory::VMem::destroy_address_space(cpp_pml4);
        return;
    }

    status = -1;
    const uint64_t cpp_deadline = Arch::Timer::ticks() + 3000;
    while (Arch::Timer::ticks() < cpp_deadline) {
        if (Process::exited(static_cast<uint32_t>(cpp_pid), status)) break;
        __asm__ volatile("hlt");
    }
    check("C++ program exited",
          Process::wait_reap(static_cast<uint32_t>(cpp_pid), status), 1);
    check("C++ program exit code", status, 0);
}

// --- the shell's `run` command -----------------------------------------------

char run_output[512];
size_t run_output_len = 0;
void run_capture(const char* text) {
    for (; *text && run_output_len + 1 < sizeof(run_output); ++text)
        run_output[run_output_len++] = *text;
    run_output[run_output_len] = 0;
}

int run_line(const char* line, const char* cwd) {
    run_output_len = 0;
    run_output[0] = 0;
    return tools_shell::run(line, run_capture, cwd).code;
}

void check_output(const char* what, const char* want) {
    size_t i = 0;
    while (want[i] && run_output[i] == want[i]) ++i;
    const bool same = want[i] == run_output[i];
    check(what, same, 1);
    if (!same) { out("--- printed ---\r\n"); out(run_output); out("\r\n---\r\n"); }
}

void run_tests() {
    out("-- programs from the filesystem (run) --\r\n");
    FS::create_directory("/elf");
    check("write /elf/hello", FS::write_file("/elf/hello", hello_elf_start,
          static_cast<size_t>(hello_elf_end - hello_elf_start)), 1);
    check("write /elf/cpp", FS::write_file("/elf/cpp", cpp_hello_elf_start,
          static_cast<size_t>(cpp_hello_elf_end - cpp_hello_elf_start)), 1);

    const char* const hello_text =
        "musl startup/TLS ok\nmusl C17 runtime ok\nmusl atexit ok\n";
    check("run /elf/hello", run_line("run /elf/hello", "/"), 0);
    check_output("musl hello output", hello_text);
    check("run with arguments, relative path", run_line("run cpp one  two", "/elf"), 0);
    check_output("argv and envp reach the program",
                 "libc++ C++17 runtime ok\nargv[1]=one\nargv[2]=two\nPWD=/elf\n");

    // More runs than there are process slots or page tables for, so a slot or
    // address space that is not given back shows up as a failure.
    int failed = 0;
    for (int i = 0; i < 40; ++i) failed += run_line("run hello", "/elf") != 0;
    check("40 more runs leak nothing", failed, 0);
    check_output("output of the last run", hello_text);

    check("run of a missing file", run_line("run /elf/none", "/"), 127);
    check("write /elf/text", FS::write_file("/elf/text",
          reinterpret_cast<const uint8_t*>("not an ELF"), 10), 1);
    check("run of a file that is no program", run_line("run text", "/elf"), 126);
    check("run of a directory", run_line("run /elf", "/"), 126);
    check("run -s is left to the shell", tools_shell::run("run -s x", run_capture).handled, 0);

    FS::remove_file("/elf/text");
    FS::remove_file("/elf/cpp");
    FS::remove_file("/elf/hello");
    FS::remove_directory("/elf");
}

} // namespace

void process_test() {
    out("\r\n=== multitasking + ELF + libc self-test ===\r\n");
    elf_tests();
    run_tests();
    scheduler_tests();
    out(failures ? "=== PROCESS TEST FAILED: " : "=== PROCESS TEST PASSED: ");
    num(failures);
    out(" failure(s), ");
    num(passes);
    out(" checks passed ===\r\n");
}

} // namespace posix
