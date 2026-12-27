// Boot-time self-test for the POSIX layer and ring-3 support.
// Built only by `make selftest`; reports on the serial port (COM1).
//
//   1. kernel-mode calls into posix::syscall() against a real, freshly
//      formatted disk (needs an IDE disk attached to the VM);
//   2. small user programs run in ring 3 and make real SYSCALLs, including
//      ones that must be refused or must fault;
//   3. the `py` command runs a script from that disk in the kernel.
#include "selftest.hpp"
#include "posix.hpp"
#include "../arch/x86_64/timer.hpp"
#include "../arch/x86_64/usermode.hpp"
#include "../drivers/ata.hpp"
#include "../drivers/serial.hpp"
#include "../fs/bastion.hpp"
#include "../fs/fs.hpp"
#include "../fs/vfs.hpp"
#include "../memory/allocator.hpp"
#include "../tools/tools_shell.hpp"

extern "C" {
extern const uint8_t user_file_start[], user_file_end[];
extern const uint8_t user_badptr_start[], user_badptr_end[];
extern const uint8_t user_pagefault_start[], user_pagefault_end[];
extern const uint8_t user_privileged_start[], user_privileged_end[];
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
    do {
        digits[n++] = static_cast<char>('0' + u % 10);
        u /= 10;
    } while (u);
    if (negative) serial::write('-');
    while (n) serial::write(digits[--n]);
}

void check(const char* what, long long got, long long want) {
    const bool ok = got == want;
    out(ok ? "PASS " : "FAIL ");
    out(what);
    out(" = ");
    num(got);
    if (!ok) {
        out(" (wanted ");
        num(want);
        out(")");
        ++failures;
    } else {
        ++passes;
    }
    out("\r\n");
}

i64 sc(u64 n, u64 a = 0, u64 b = 0, u64 c = 0, u64 d = 0, u64 e = 0) {
    return posix::syscall(n, a, b, c, d, e, 0);
}

u64 addr(const void* p) { return reinterpret_cast<u64>(p); }

// FS:: front-end over the VFS: save a file, read it back, and leave a marker
// on the volume so the next boot can prove it persisted.
void fs_tests() {
    out("-- FS:: over VFS --\r\n");
    out("root volume: ");
    out(FS::is_ram_backed() ? "RAM disk" : "disk");
    out("\r\n");
    // Bastion refuses every removal while its gate is sealed (e.g. no disk to
    // attest); that is Bastion's job and stays, so expect it either way.
    const bool sealed = FS::Bastion::root_immutable();
    out(sealed ? "bastion gate: sealed (removals refused)\r\n" : "bastion gate: open\r\n");
    const long long removed = sealed ? 0 : 1;

    uint8_t previous[64];
    size_t previous_size = 0;
    if (FS::read_file("/persist.txt", previous, sizeof(previous) - 1, previous_size)) {
        previous[previous_size] = 0;
        out("found from previous boot: ");
        out(reinterpret_cast<const char*>(previous));
        out("\r\n");
    } else {
        out("no /persist.txt from a previous boot\r\n");
    }

    // A file put on the volume by the host (mcopy) before boot, if any.
    uint8_t from_host[64];
    size_t from_host_size = 0;
    if (FS::read_file("/host.txt", from_host, sizeof(from_host) - 1, from_host_size)) {
        from_host[from_host_size] = 0;
        out("found host-written /host.txt: ");
        out(reinterpret_cast<const char*>(from_host));
        out("\r\n");
    }

    const char text[] = "saved by the zanop selftest";
    const size_t text_size = sizeof(text) - 1;
    check("write_file /persist.txt",
          FS::write_file("/persist.txt", reinterpret_cast<const uint8_t*>(text), text_size), 1);
    uint8_t back[64] = {0};
    size_t back_size = 0;
    check("read_file /persist.txt", FS::read_file("/persist.txt", back, sizeof(back), back_size), 1);
    check("read-back size", static_cast<long long>(back_size), static_cast<long long>(text_size));
    bool same = back_size == text_size;
    for (size_t i = 0; same && i < text_size; ++i)
        if (back[i] != static_cast<uint8_t>(text[i])) same = false;
    check("read-back matches", same, 1);

    // Overwriting with something shorter must not keep the old tail.
    check("rewrite shorter", FS::write_file("/t_short.txt", reinterpret_cast<const uint8_t*>(text), text_size), 1);
    check("rewrite shorter (2)", FS::write_file("/t_short.txt", reinterpret_cast<const uint8_t*>("hi"), 2), 1);
    size_t size = 0;
    FS::file_size("/t_short.txt", size);
    check("shorter size", static_cast<long long>(size), 2);
    check("remove /t_short.txt", FS::remove_file("/t_short.txt"), removed);
    check("file gone iff removal allowed", FS::file_size("/t_short.txt", size), 1 - removed);

    check("create_directory /fs_dir", FS::create_directory("/fs_dir"), 1);
    check("is_directory /fs_dir", FS::is_directory("/fs_dir"), 1);
    check("create_file /fs_dir/n.txt", FS::create_file("/fs_dir/n.txt", "note"), 1);
    check("directory_entry_count /fs_dir", static_cast<long long>(FS::directory_entry_count("/fs_dir")), 1);
    FS::DirectoryEntry entry;
    check("directory_entry /fs_dir 0", FS::directory_entry("/fs_dir", 0, entry), 1);
    check("remove_directory non-empty refused", FS::remove_directory("/fs_dir"), 0);
    check("remove /fs_dir/n.txt", FS::remove_file("/fs_dir/n.txt"), removed);
    check("remove_directory /fs_dir", FS::remove_directory("/fs_dir"), removed);
    check("/system/bin protected", FS::remove_directory("/system/bin"), 0);
    // Relative names still work (Notes saves "note.txt").
    check("create_file relative name", FS::create_file("rel_note.txt", "hello"), 1);
    check("relative file visible at /rel_note.txt", FS::file_size("/rel_note.txt", size), 1);
    // The per-path seal covers /system, /etc and /boot only: a user's own file
    // outside them is removable under any spelling whenever the gate is open.
    check("remove_file //./rel_note.txt (outside the sealed trees)",
          FS::remove_file("//./rel_note.txt"), removed);
    // A refusal says why.
    check("removal of a missing file reports it",
          FS::remove_file("/no_such_file.txt") == false &&
          FS::last_remove_error()[0] != 0, 1);
    check("a removal that works clears the reason",
          FS::create_file("/reason.txt", "x") && FS::remove_file("/reason.txt") == (removed == 1) &&
          (sealed || FS::last_remove_error()[0] == 0), 1);
    check("a system folder says it is protected",
          FS::remove_directory("/system/bin") == false && FS::last_remove_error()[0] != 0, 1);
    check("/system via spelling stays protected", FS::remove_directory("/x/../system/bin"), 0);
    // Case-insensitive metadata.
    FS::create_file("/MetaCase.txt", "x");
    FS::chmod("/MetaCase.txt", 0600);
    uint16_t uid = 0, gid = 0, mode = 0;
    FS::stat_metadata("/metacase.txt", uid, gid, mode);
    check("chmod visible through other case", mode, 0600);
    check("chmod on missing path fails", FS::chmod("/nope.txt", 0600), 0);
    // A file that would not fit FS::DirectoryEntry (48 bytes) is skipped, not
    // cut off. FS::create_file refuses a name this long, so make the file
    // through the VFS: the point is that FS:: listings skip it instead of
    // cutting it off. The VFS caps one path component at NAME_MAX_LEN (64)
    // bytes, so the name must be longer than 47 and shorter than 64.
    const char* long_name = "/a_really_long_file_name_that_will_not_fit_in_a_dir_entry.txt";
    size_t long_written = 0;
    check("long-name file created through VFS",
          VFS::write(long_name, 0, "x", 1, long_written) == VFS::Error::Ok && long_written == 1, 1);
    size_t listed = FS::directory_entry_count("/");
    bool all_real = true;
    for (size_t i = 0; i < listed; ++i) {
        FS::DirectoryEntry e;
        if (!FS::directory_entry("/", i, e) || !FS::is_directory("/")) {
            all_real = false;
            continue;                                      // e was not filled in
        }
        char path[64] = "/";
        size_t n = 1;
        for (const char* c = e.name; *c && n < 62; ++c) path[n++] = *c;
        path[n] = 0;
        size_t sz;
        if (!e.is_directory && !FS::file_size(path, sz)) all_real = false;
    }
    check("every listed name exists", all_real, 1);
    // Leave the volume as found, except /persist.txt: the next boot reads that
    // marker to prove the data persisted. Bastion may refuse removals; that is
    // fine, so these are best effort (VFS::unlink here is only for the
    // test-created long-name file, which FS:: cannot name).
    FS::remove_file("/rel_note.txt");
    FS::remove_file("/MetaCase.txt");
    if (!sealed) VFS::unlink(long_name);
    out("free bytes: ");
    num(static_cast<long long>(FS::free_bytes()));
    out("\r\n");
}

void kernel_mode_tests() {
    out("-- kernel-mode syscalls --\r\n");
    out("ata devices: ");
    num(static_cast<long long>(Drivers::ATA::device_count()));
    out("\r\n");
    if (!FS::is_mounted() && Drivers::ATA::device_count() > 0) {
        out("formatting disk 0: ");
        num(FS::format(0));
        out("\r\n");
    }
    check("filesystem mounted", FS::is_mounted(), 1);
    fs_tests();

    UtsName u;
    sc(nr::UNAME, addr(&u));
    out("uname: ");
    out(u.sysname);
    out(" ");
    out(u.release);
    out(" ");
    out(u.machine);
    out("\r\n");

    check("mkdir /t", sc(nr::MKDIR, addr("/t"), 0755), 0);
    check("mkdir /t again -> EEXIST", sc(nr::MKDIR, addr("/t"), 0755), -err::EXIST);
    const i64 fd = sc(nr::OPEN, addr("/t/a.txt"), oflag::RDWR | oflag::CREAT, 0644);
    check("open /t/a.txt (create)", fd >= 3, 1);
    const char msg[] = "hello from posix";
    check("write 16 bytes", sc(nr::WRITE, fd, addr(msg), 16), 16);
    check("lseek 0", sc(nr::LSEEK, fd, 0, seek::SET), 0);
    char buf[32] = {0};
    check("read 16 bytes", sc(nr::READ, fd, addr(buf), 16), 16);
    bool same = true;
    for (int i = 0; i < 16; ++i)
        if (buf[i] != msg[i]) same = false;
    check("read-back matches", same, 1);
    Stat st;
    sc(nr::FSTAT, fd, addr(&st));
    check("fstat size", st.st_size, 16);
    check("pwrite at 20", sc(nr::PWRITE64, fd, addr("XY"), 2, 20), 2);
    sc(nr::FSTAT, fd, addr(&st));
    check("size after pwrite", st.st_size, 22);
    check("ftruncate 5", sc(nr::FTRUNCATE, fd, 5), 0);
    sc(nr::FSTAT, fd, addr(&st));
    check("size after truncate", st.st_size, 5);
    check("close", sc(nr::CLOSE, fd), 0);
    check("close again -> EBADF", sc(nr::CLOSE, fd), -err::BADF);
    check("rename a.txt -> b.txt", sc(nr::RENAME, addr("/t/a.txt"), addr("/t/b.txt")), 0);
    check("stat old name -> ENOENT", sc(nr::STAT, addr("/t/a.txt"), addr(&st)), -err::NOENT);
    const i64 dfd = sc(nr::OPEN, addr("/t"), oflag::RDONLY | oflag::DIRECTORY);
    u8 dirents[256];
    const i64 n = sc(nr::GETDENTS64, dfd, addr(dirents), sizeof(dirents));
    check("getdents64 returns entries", n > 0, 1);
    sc(nr::CLOSE, dfd);
    check("chdir /t", sc(nr::CHDIR, addr("/t")), 0);
    check("rmdir non-empty -> ENOTEMPTY", sc(nr::RMDIR, addr("/t")), -err::NOTEMPTY);
    sc(nr::CHDIR, addr("/"));
    check("unlink b.txt", sc(nr::UNLINK, addr("/t/b.txt")), 0);
    check("rmdir /t", sc(nr::RMDIR, addr("/t")), 0);
    const i64 m = sc(nr::MMAP, 0, 8192, 3, mmapf::ANONYMOUS | mmapf::PRIVATE, static_cast<u64>(-1));
    check("mmap 8192", m > 0, 1);
    check("munmap", sc(nr::MUNMAP, m, 8192), 0);
    check("unknown syscall -> ENOSYS", sc(9999), -err::NOSYS);
}

// Copies a program to the start of the user region and runs it in ring 3.
long long run_user(const uint8_t* start, const uint8_t* end) {
    using namespace Arch::UserMode;
    uint8_t* base = reinterpret_cast<uint8_t*>(USER_BASE);
    for (uint64_t i = 0; i < USER_SIZE; ++i) base[i] = 0;
    for (const uint8_t* p = start; p < end; ++p) base[p - start] = *p;
    return run(USER_BASE, USER_BASE + USER_SIZE - 64, 9000);
}

bool interrupts_enabled() {
    uint64_t flags;
    __asm__ volatile("pushfq\n\tpopq %0" : "=r"(flags));
    return (flags & 0x200) != 0;
}

void ring3_tests() {
    out("-- ring 3 --\r\n");
    check("user region made accessible", Arch::UserMode::prepare_region(), 1);

    check("user program: file I/O, regs preserved, getpid (exit code = bytes written)",
          run_user(user_file_start, user_file_end), 30);
    i64 fd = sc(nr::OPEN, addr("/user.txt"), oflag::RDONLY);
    char buf[40] = {0};
    check("file written by user program: read size", sc(nr::READ, fd, addr(buf), sizeof(buf)), 30);
    const char want[] = "Hello from ring 3 via SYSCALL\n";
    bool same = true;
    for (int i = 0; i < 30; ++i)
        if (buf[i] != want[i]) same = false;
    check("file written by user program: content", same, 1);
    sc(nr::CLOSE, fd);

    check("user program run a second time", run_user(user_file_start, user_file_end), 30);
    check("kernel pointers rejected with EFAULT (exit code 14)",
          run_user(user_badptr_start, user_badptr_end), 14);
    check("user read of kernel memory -> page fault (#PF)",
          run_user(user_pagefault_start, user_pagefault_end), -1014);
    check("user privileged instruction -> #GP",
          run_user(user_privileged_start, user_privileged_end), -1013);

    check("kernel still in kernel mode", posix::in_user_context(), 0);
    check("interrupts enabled after returning", interrupts_enabled(), 1);
    check("kernel-mode syscall works afterwards", sc(nr::UNLINK, addr("/user.txt")), 0);
}

// The kernel heap grows past its initial size into the RAM the memory map
// reports (src/memory/allocator.cpp).
void heap_tests() {
    out("-- kernel heap --\r\n");
    check("heap may grow past its initial size", Memory::heap_capacity() > Memory::HEAP_INITIAL_SIZE, 1);
    const size_t free_before = Memory::free_bytes();
    constexpr size_t BIG = 1024 * 1024;
    auto* big = static_cast<uint8_t*>(Memory::allocate(BIG, 4096));
    check("1 MiB, 4096-aligned allocation", big != nullptr, 1);
    if (big == nullptr) return;
    check("allocation is 4096-aligned", (reinterpret_cast<uintptr_t>(big) & 4095) == 0, 1);
    check("heap grew to hold it", Memory::heap_size() > BIG, 1);
    for (size_t i = 0; i < BIG; i += 4096) big[i] = static_cast<uint8_t>(i >> 12);
    big[BIG - 1] = 0x5A;
    bool same = big[BIG - 1] == 0x5A;
    for (size_t i = 0; i < BIG; i += 4096) same = same && big[i] == static_cast<uint8_t>(i >> 12);
    check("grown memory holds what was written", same, 1);
    auto* aligned = static_cast<uint8_t*>(Memory::allocate(300 * 1024, 64));
    check("300 KiB, 64-aligned allocation", aligned != nullptr && (reinterpret_cast<uintptr_t>(aligned) & 63) == 0, 1);
    Memory::deallocate(aligned);
    Memory::deallocate(big);
    // Growth past an in-use last block costs one block header (24 bytes).
    check("freeing returns the memory", Memory::free_bytes() + 64 >= free_before, 1);
}

// The `py` command, through the same entry point the shells use: the
// interpreter runs in the kernel on its own stack, with SSE for its floats.
// The script covers what differs from the host unit tests (make test-kpy):
// float arithmetic, exceptions leaving through the kernel's non-local exit,
// and the stack check that ends runaway recursion.
char py_output[512];
size_t py_output_len = 0;
void py_capture(const char* text) {
    for (; *text && py_output_len + 1 < sizeof(py_output); ++text) py_output[py_output_len++] = *text;
    py_output[py_output_len] = 0;
}
bool text_equal(const char* a, const char* b) {
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}
void py_tests() {
    const char* script =
        "def fib(n):\n"
        "    if n < 2:\n"
        "        return n\n"
        "    return fib(n - 1) + fib(n - 2)\n"
        "def deep(n):\n"
        "    return deep(n + 1)\n"
        "print(fib(15), 7 / 2, f\"{3.14159:.2f}\")\n"
        "try:\n"
        "    x = 1 // 0\n"
        "except ZeroDivisionError as e:\n"
        "    print(\"caught\", e)\n"
        "finally:\n"
        "    print(\"cleanup\")\n"
        "try:\n"
        "    deep(0)\n"
        "except RuntimeError as e:\n"
        "    print(e)\n"
        "raise ValueError(\"uncaught\")\n";
    const char* expected =
        "610 3.5 3.14\n"
        "caught division by zero\n"
        "cleanup\n"
        "maximum recursion depth exceeded\n"
        "ValueError: uncaught\n";
    size_t size = 0;
    while (script[size]) ++size;
    check("write /py_test.py", FS::write_file("/py_test.py", reinterpret_cast<const uint8_t*>(script), size), 1);
    py_output_len = 0;
    py_output[0] = 0;
    const tools_shell::Result result = tools_shell::run("py /py_test.py", py_capture);
    check("py command handled", result.handled, 1);
    check("py exit code after an uncaught exception", result.code, 1);
    const bool same = text_equal(py_output, expected);
    check("py script output", same, 1);
    if (!same) { out("--- py printed ---\r\n"); out(py_output); out("\r\n---\r\n"); }
    // sys.argv comes from the shell's command line, and sys.exit() leaves
    // through the same non-local exit with its status as the command's.
    const char* exit_script =
        "import sys\n"
        "print(sys.argv)\n"
        "try:\n"
        "    sys.exit(7)\n"
        "finally:\n"
        "    print(\"cleanup\")\n";
    size = 0;
    while (exit_script[size]) ++size;
    check("write /py_exit.py", FS::write_file("/py_exit.py", reinterpret_cast<const uint8_t*>(exit_script), size), 1);
    py_output_len = 0;
    py_output[0] = 0;
    const tools_shell::Result exited = tools_shell::run("py /py_exit.py a b", py_capture);
    check("py exit code from sys.exit(7)", exited.code, 7);
    const bool argv_same = text_equal(py_output, "['/py_exit.py', 'a', 'b']\ncleanup\n");
    check("py sys.argv output", argv_same, 1);
    if (!argv_same) { out("--- py printed ---\r\n"); out(py_output); out("\r\n---\r\n"); }
    FS::remove_file("/py_exit.py");
    // The os module on the real filesystem, from the directory the shell is in.
    const char* os_script =
        "import os\n"
        "print(os.getcwd(), os.listdir())\n"
        "print(os.path.exists('f.txt'), os.path.exists('/py_dir'), os.path.exists('nope'))\n"
        "print('py_dir' in os.listdir('/'), 'f.txt' in os.listdir('/'))\n"
        "os.listdir('/py_dir/f.txt')\n";
    size = 0;
    while (os_script[size]) ++size;
    check("create /py_dir", FS::create_directory("/py_dir"), 1);
    check("write /py_dir/f.txt", FS::write_file("/py_dir/f.txt", reinterpret_cast<const uint8_t*>("x"), 1), 1);
    check("write /py_os.py", FS::write_file("/py_os.py", reinterpret_cast<const uint8_t*>(os_script), size), 1);
    py_output_len = 0;
    py_output[0] = 0;
    check("py exit code after NotADirectoryError", tools_shell::run("py /py_os.py", py_capture, "/py_dir").code, 1);
    const bool os_same = text_equal(py_output,
        "/py_dir ['f.txt']\n"
        "True True False\n"
        "True False\n"
        "NotADirectoryError: [Errno 20] Not a directory: '/py_dir/f.txt'\n");
    check("py os module output", os_same, 1);
    if (!os_same) { out("--- py printed ---\r\n"); out(py_output); out("\r\n---\r\n"); }
    FS::remove_file("/py_os.py");
    // open() on the real filesystem: write, append and read back, relative
    // paths from the shell's directory, and a file left open when the script
    // dies is still written out.
    const char* file_script =
        "f = open('/py_dir/out.txt', 'w')\n"
        "f.write('one\\n')\n"
        "f.write('two\\n')\n"
        "f.close()\n"
        "a = open('out.txt', 'a')\n"
        "a.write('three\\n')\n"
        "a.close()\n"
        "for line in open('out.txt'):\n"
        "    print(line, end='')\n"
        "print(open('/py_dir/out.txt').readlines())\n"
        "open('empty.txt', 'w').close()\n"
        "print(open('empty.txt').read() == '')\n"
        "left = open('left.txt', 'w')\n"
        "left.write('kept\\n')\n"
        "open('/py_dir/none.txt')\n";
    size = 0;
    while (file_script[size]) ++size;
    check("write /py_file.py", FS::write_file("/py_file.py", reinterpret_cast<const uint8_t*>(file_script), size), 1);
    py_output_len = 0;
    py_output[0] = 0;
    check("py exit code after FileNotFoundError", tools_shell::run("py /py_file.py", py_capture, "/py_dir").code, 1);
    const bool file_same = text_equal(py_output,
        "one\ntwo\nthree\n"
        "['one\\n', 'two\\n', 'three\\n']\n"
        "True\n"
        "FileNotFoundError: [Errno 2] No such file or directory: '/py_dir/none.txt'\n");
    check("py open() output", file_same, 1);
    if (!file_same) { out("--- py printed ---\r\n"); out(py_output); out("\r\n---\r\n"); }
    size_t file_bytes = 0;
    check("py wrote /py_dir/out.txt", FS::file_size("/py_dir/out.txt", file_bytes) && file_bytes == 14, 1);
    uint8_t left[8] = {};
    check("py wrote out the file left open",
          FS::read_file("/py_dir/left.txt", left, sizeof(left) - 1, file_bytes) && file_bytes == 5 &&
          text_equal(reinterpret_cast<const char*>(left), "kept\n"), 1);
    // Importing files: one next to the script, one from the root directory,
    // and one that raises, which leaves through nested non-local exits.
    const char* import_script =
        "import near, py_far\n"
        "print(near.twice(4), near.Box(3).n, py_far.near == near, __name__)\n"
        "try:\n"
        "    import bad\n"
        "except ZeroDivisionError as e:\n"
        "    print('caught', e)\n"
        "import missing\n";
    const char* near_module =
        "import py_far\n"
        "factor = 2\n"
        "def twice(n):\n"
        "    return n * factor\n"
        "class Box:\n"
        "    def __init__(self, n):\n"
        "        self.n = twice(n)\n"
        "print('loaded', __name__)\n";
    const char* far_module = "import near\nprint('loaded', __name__)\n";
    const char* bad_module = "1 // 0\n";
    const struct { const char* path; const char* text; } import_files[] = {
        {"/py_dir/main.py", import_script},
        {"/py_dir/near.py", near_module},
        {"/py_far.py", far_module},
        {"/py_dir/bad.py", bad_module},
    };
    for (const auto& f : import_files) {
        size = 0;
        while (f.text[size]) ++size;
        check("write a module", FS::write_file(f.path, reinterpret_cast<const uint8_t*>(f.text), size), 1);
    }
    py_output_len = 0;
    py_output[0] = 0;
    check("py exit code after ModuleNotFoundError", tools_shell::run("py /py_dir/main.py", py_capture).code, 1);
    const bool import_same = text_equal(py_output,
        "loaded py_far\n"
        "loaded near\n"
        "8 6 True __main__\n"
        "caught division by zero\n"
        "ModuleNotFoundError: No module named 'missing'\n");
    check("py file imports output", import_same, 1);
    if (!import_same) { out("--- py printed ---\r\n"); out(py_output); out("\r\n---\r\n"); }
    for (const auto& f : import_files) FS::remove_file(f.path);
    // math uses the SSE square root here, unlike some host builds, and time
    // runs on the PIT and the RTC, which the host tests replace.
    const char* math_script =
        "import math, time\n"
        "print(math.sqrt(2), math.sin(1), math.cos(100000), math.exp(1), math.log(10))\n"
        "print(math.sqrt(16) == 4, math.pow(2, 10), math.floor(-2.5), math.atan2(1, 1))\n"
        "start = time.time()\n"
        "time.sleep(0.5)\n"
        "passed = time.time() - start\n"
        "print(start > 1700000000, passed >= 0.5, passed < 1)\n";
    size = 0;
    while (math_script[size]) ++size;
    check("write /py_math.py", FS::write_file("/py_math.py", reinterpret_cast<const uint8_t*>(math_script), size), 1);
    py_output_len = 0;
    py_output[0] = 0;
    const uint64_t rtc_before = Arch::Timer::unix_time();
    check("py exit code of the math and time script", tools_shell::run("py /py_math.py", py_capture).code, 0);
    const bool math_same = text_equal(py_output,
        "1.414214 0.841471 -0.999361 2.718282 2.302585\n"
        "True 1024.0 -3 0.785398\n"
        "True True True\n");
    check("py math and time output", math_same, 1);
    if (!math_same) { out("--- py printed ---\r\n"); out(py_output); out("\r\n---\r\n"); }
    FS::remove_file("/py_math.py");
    // The PIT against the RTC: three seconds on one are three on the other,
    // give or take the second the RTC was in.
    Arch::Timer::wait_until(Arch::Timer::ticks() + 3 * Arch::Timer::frequency());
    const uint64_t rtc_passed = Arch::Timer::unix_time() - rtc_before;
    check("RTC advances with the timer", rtc_passed >= 3 && rtc_passed <= 6, 1);
    FS::remove_file("/py_file.py");
    FS::remove_file("/py_dir/out.txt");
    FS::remove_file("/py_dir/left.txt");
    FS::remove_file("/py_dir/empty.txt");
    FS::remove_file("/py_dir/f.txt");
    FS::remove_directory("/py_dir");
    py_output_len = 0;
    check("a line that is not a tool is left alone", tools_shell::run("pyx", py_capture).handled, 0);
    FS::remove_file("/py_test.py");
}

} // namespace

void selftest() {
    out("\r\n=== POSIX + ring-3 self-test ===\r\n");
    heap_tests();
    kernel_mode_tests();
    ring3_tests();
    py_tests();
    out(failures ? "=== SELF-TEST FAILED: " : "=== SELF-TEST PASSED: ");
    num(failures);
    out(" failure(s), ");
    num(passes);
    out(" checks passed ===\r\n");
}

} // namespace posix
