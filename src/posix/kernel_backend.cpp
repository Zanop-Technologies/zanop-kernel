// Binds the portable POSIX core (posix.cpp) to the running Zanop kernel.
#include "posix.hpp"
#include "../dynlink.hpp"
#include "../fs/fs.hpp"
#include "../memory/allocator.hpp"
#include "../memory/vmem.hpp"
#include "../process.hpp"
#include "../process_vm.hpp"
#include "../signals.hpp"
#include "../terminal.hpp"
#include "../auth/auth_identity.hpp"

namespace posix {
namespace {

// The filesystem keeps whole files per entry and has no partial I/O, so
// read/write/truncate go through one temporary buffer sized to the file.
// That makes them O(file size) and bounds files by the free kernel heap (up to 64 MiB);
// see docs/posix.md.
constexpr u64 MAX_FILE_BYTES = 0xFFFFFFFFull; // on-disk size field is 32 bits

bool starts_with(const char* s, const char* prefix) {
    for (usize i = 0; prefix[i]; ++i)
        if (s[i] != prefix[i]) return false;
    return true;
}

i64 denied(const char* path) {
    return starts_with(path, "/system/") ? -err::ACCES : -err::IO;
}

u8* alloc_zeroed(usize size) {
    u8* p = static_cast<u8*>(Memory::allocate(size ? size : 1, 1));
    if (!p) return nullptr;
    for (usize i = 0; i < size; ++i) p[i] = 0;
    return p;
}

i64 k_stat(const char* path, FsStat* out) {
    uint16_t uid = 0;
    uint16_t gid = 0;
    uint16_t mode = 0;
    if (FS::is_directory(path)) {
        out->is_dir = true;
        out->size = 0;
        if (!FS::stat_metadata(path, uid, gid, mode)) mode = 0755;
    } else {
        size_t size = 0;
        if (!FS::file_size(path, size)) return -err::NOENT;
        out->is_dir = false;
        out->size = size;
        if (!FS::stat_metadata(path, uid, gid, mode)) mode = 0644;
    }
    out->uid = uid;
    out->gid = gid;
    out->mode = mode;
    return 0;
}

i64 k_read(const char* path, u64 offset, void* buffer, usize count) {
    size_t size = 0;
    if (!FS::file_size(path, size)) return -err::NOENT;
    if (offset >= size) return 0;
    const usize avail = static_cast<usize>(size - offset);
    if (count > avail) count = avail;
    u8* out = static_cast<u8*>(buffer);

    if (!FS::is_mounted()) { // RAM-only file (256 byte content)
        const char* content = FS::read_file(path);
        if (!content) return -err::IO;
        for (usize i = 0; i < count; ++i) out[i] = static_cast<u8>(content[offset + i]);
        return static_cast<i64>(count);
    }
    u8* tmp = static_cast<u8*>(Memory::allocate(size, 1));
    if (!tmp) return -err::NOMEM;
    size_t got = 0;
    const bool ok = FS::read_file(path, tmp, size, got);
    if (ok && got >= offset + count)
        for (usize i = 0; i < count; ++i) out[i] = tmp[offset + i];
    Memory::deallocate(tmp);
    return (ok && got >= offset + count) ? static_cast<i64>(count) : -err::IO;
}

// Rewrites a file as `new_size` bytes whose prefix is the old content,
// optionally overlaid with `data` at `offset`.
i64 rewrite(const char* path, usize new_size, u64 offset, const void* data, usize count) {
    if (!FS::is_mounted()) return -err::ROFS;
    size_t old = 0;
    if (!FS::file_size(path, old)) return -err::NOENT;
    const usize cap = new_size > old ? new_size : old;
    if (cap == 0) return FS::write_file(path, nullptr, 0) ? 0 : -err::IO;
    u8* buf = alloc_zeroed(cap);
    if (!buf) return -err::NOMEM;
    size_t got = 0;
    if (old && !FS::read_file(path, buf, old, got)) {
        Memory::deallocate(buf);
        return -err::IO;
    }
    const u8* in = static_cast<const u8*>(data);
    for (usize i = 0; i < count; ++i) buf[offset + i] = in[i];
    const bool ok = FS::write_file(path, buf, new_size);
    Memory::deallocate(buf);
    return ok ? 0 : -err::NOSPC;
}

i64 k_write(const char* path, u64 offset, const void* buffer, usize count) {
    if (!FS::is_mounted()) return -err::ROFS;
    const u64 end = offset + count;
    if (end < offset || end > MAX_FILE_BYTES) return -err::FBIG;
    size_t old = 0;
    if (!FS::file_size(path, old)) return -err::NOENT;
    const usize new_size = end > old ? static_cast<usize>(end) : old;
    const i64 r = rewrite(path, new_size, offset, buffer, count);
    return r < 0 ? r : static_cast<i64>(count);
}

i64 k_truncate(const char* path, u64 size) {
    if (size > MAX_FILE_BYTES) return -err::FBIG;
    return rewrite(path, static_cast<usize>(size), 0, nullptr, 0);
}

i64 k_create(const char* path) { return FS::create_file(path, "") ? 0 : -err::NOSPC; }
i64 k_unlink(const char* path) { return FS::remove_file(path) ? 0 : denied(path); }
i64 k_mkdir(const char* path) { return FS::create_directory(path) ? 0 : -err::NOSPC; }
i64 k_rmdir(const char* path) { return FS::remove_directory(path) ? 0 : denied(path); }

i64 k_rename(const char* from, const char* to) {
    if (!FS::is_mounted()) return -err::ROFS;
    if (starts_with(from, "/system/") || starts_with(to, "/system/")) return -err::ACCES;
    size_t size = 0;
    if (!FS::file_size(from, size)) return -err::NOENT;
    u8* buf = nullptr;
    if (size) {
        buf = static_cast<u8*>(Memory::allocate(size, 1));
        if (!buf) return -err::NOMEM;
        size_t got = 0;
        if (!FS::read_file(from, buf, size, got)) {
            Memory::deallocate(buf);
            return -err::IO;
        }
    }
    const bool wrote = FS::write_file(to, buf, size);
    if (buf) Memory::deallocate(buf);
    if (!wrote) return -err::NOSPC;
    if (!FS::remove_file(from)) {
        FS::remove_file(to); // roll back so the file is not duplicated
        return -err::IO;
    }
    return 0;
}

i64 k_readdir(const char* path, usize index, DirEntry* out) {
    FS::DirectoryEntry e;
    if (!FS::directory_entry(path, index, e)) return 0;
    usize i = 0;
    while (i + 1 < PATH_LIMIT && e.name[i]) {
        out->name[i] = e.name[i];
        ++i;
    }
    out->name[i] = '\0';
    out->is_dir = e.is_directory;
    return 1;
}

// Sleeps until the next interrupt. System calls from ring 3 run with
// interrupts masked, where a bare hlt would never wake up, so they are let in
// for the wait. The scheduler is held meanwhile: all programs share one
// system-call stack, and another one must not run on top of this frame.
void wait_for_interrupt() {
    u64 flags;
    __asm__ volatile("pushfq; popq %0" : "=r"(flags));
    if (flags & 0x200) {
        __asm__ volatile("hlt");
        return;
    }
    Process::hold_scheduler();
    __asm__ volatile("sti; hlt; cli" : : : "memory");
    Process::release_scheduler();
}

i64 k_con_read(void* buffer, usize count) {
    u8* out = static_cast<u8*>(buffer);
    usize n = 0;
    while (n < count) { // line-buffered: returns after a newline
        char c;
        if (!Terminal::try_read(c)) {
            wait_for_interrupt();
            continue;
        }
        out[n++] = static_cast<u8>(c);
        if (c == '\n') break;
    }
    return static_cast<i64>(n);
}

void (*console_print)(const char* text) = nullptr;

i64 k_con_write(const void* buffer, usize count) {
    const u8* bytes = static_cast<const u8*>(buffer);
    if (!console_print) {
        Terminal::write_bytes(bytes, count);
        return static_cast<i64>(count);
    }
    char chunk[128];
    usize n = 0;
    for (usize i = 0; i < count; ++i) {
        if (bytes[i]) chunk[n++] = static_cast<char>(bytes[i]); // the sink takes text: NULs are dropped
        if (n + 1 == sizeof(chunk) || i + 1 == count) {
            chunk[n] = '\0';
            console_print(chunk);
            n = 0;
        }
    }
    return static_cast<i64>(count);
}

u32 k_cur_pid() { return Process::current_pid(); }
u32 k_cur_uid() { return auth::current_uid(); }
u32 k_cur_gid() { return auth::current_gid(); }

bool k_pid_alive(u32 pid) {
    Process::ProcessInfo info;
    for (size_t i = 0; Process::info(i, info); ++i)
        if (info.pid == pid && info.state != Process::State::Exited) return true;
    return false;
}

i64 k_exit(u32 pid, int status) { return Process::terminate(pid, status) ? 0 : -err::PERM; }
i64 k_kill(u32 pid, int signal) { return Signals::raise(pid, signal) ? 0 : -err::INVAL; }
i64 k_yield() { return Process::yield() ? 0 : -err::AGAIN; }
void* k_alloc(usize size, usize align) { return Memory::allocate(size, align); }
void k_free(void* p) { Memory::deallocate(p); }

// ---- ELF process management -------------------------------------------------
// Implemented over ProcessVM::load_elf + Process::elf_spawn. The image is
// read whole through the FS backend (files are bounded by the kernel heap).

// Keeps the timer from switching processes while a program is being loaded.
struct SchedulerHold {
    SchedulerHold() { Process::hold_scheduler(); }
    ~SchedulerHold() { Process::release_scheduler(); }
};

i64 k_exec(const char* path, const char* const* argv, const char* const* envp) {
    const SchedulerHold hold;
    size_t size = 0;
    if (!FS::file_size(path, size)) return -err::NOENT;
    if (size == 0) return -err::NOEXEC;
    u8* image = static_cast<u8*>(Memory::allocate(size, 1));
    if (!image) return -err::NOMEM;
    size_t got = 0;
    const bool ok = FS::read_file(path, image, size, got);
    if (!ok || got != size) { Memory::deallocate(image); return -err::IO; }

    // New address space for the child.
    const uintptr_t pml4 = Memory::VMem::create_address_space();
    if (pml4 == 0) { Memory::deallocate(image); return -err::NOMEM; }

    const ProcessVM::LoadResult r = ProcessVM::load_elf(pml4, image, size, argv, envp);
    Memory::deallocate(image);
    if (!r.ok) { Memory::VMem::destroy_address_space(pml4); return -err::NOEXEC; }

    // Dynamic images (PT_INTERP + PT_DYNAMIC) are recognised by the loader
    // but not runnable yet: Stage 1 of dynamic linking only records them.
    // Ask the dynlink seam so the answer and the message live in one place.
    if (r.dynamic) {
        DynLink::DynImageInfo info{};
        info.dynamic = r.dynamic;
        info.entry = r.entry;
        info.dynamic_address = r.dynamic_address;
        for (size_t i = 0; i < sizeof(info.interp_path) && r.interp[i]; ++i)
            info.interp_path[i] = r.interp[i];
        if (DynLink::link_image(info) < 0) {
            Memory::VMem::destroy_address_space(pml4);
            return -err::NOEXEC;
        }
    }

    const int pid = Process::elf_spawn(path, pml4, r.entry, r.stack_top,
                                       r.brk_base);
    if (pid < 0) { Memory::VMem::destroy_address_space(pml4); return -err::AGAIN; }
    return pid;
}

i64 k_wait(u32 pid, int* status) {
    int st = 0;
    if (pid != 0 && pid != static_cast<u32>(-1)) {
        // The kernel (the shell) sleeps until the program ends. A ring-3
        // caller cannot be switched away from inside a system call yet, so it
        // gets ECHILD while the child still runs.
        while (!Process::wait_reap(pid, st)) {
            if (Process::current_address_space() != 0 || !k_pid_alive(pid))
                return -err::CHILD;
            __asm__ volatile("hlt");
        }
    } else {
        // Any child: scan the table for a zombie.
        bool found = false;
        Process::ProcessInfo info;
        for (size_t i = 1; Process::info(i, info); ++i) {
            int code = 0;
            if (Process::wait_reap(info.pid, code)) { found = true; pid = info.pid; st = code; break; }
        }
        if (!found) return 0;
    }
    // `status` is written by the syscall layer (which validated the pointer).
    // Encode as wait() does: exit status in bits 15..8.
    if (status) *status = (st & 0xFF) << 8;
    return pid;
}

u64 k_brk(u64 new_brk) {
    const uintptr_t pml4 = Process::current_address_space();
    if (pml4 == 0) return 0;   // the kernel itself has no break
    return Process::process_brk(pml4, new_brk);
}

i64 k_mmap(u64 address, u64 length, u64 prot, u64 flags, i64, u64) {
    const uintptr_t pml4 = Process::current_address_space();
    if (pml4 == 0) return -err::NOSYS;
    const uintptr_t mapped = ProcessVM::mmap(
        pml4, static_cast<uintptr_t>(address), static_cast<usize>(length),
        (flags & mmapf::FIXED) != 0, static_cast<uintptr_t>(prot));
    return mapped == 0 ? -err::NOMEM : static_cast<i64>(mapped);
}

i64 k_munmap(u64 address, u64 length) {
    const uintptr_t pml4 = Process::current_address_space();
    if (pml4 == 0) return -err::NOSYS;
    return ProcessVM::munmap(pml4, static_cast<uintptr_t>(address),
                             static_cast<usize>(length))
               ? 0 : -err::INVAL;
}

i64 k_arch_prctl(u64 code, u64 address) {
    if (code == archprctl::SET_FS)
        return Process::set_fs_base(address) ? 0 : -err::INVAL;
    if (code == archprctl::GET_FS) {
        *reinterpret_cast<u64*>(address) = Process::get_fs_base();
        return 0;
    }
    return -err::INVAL;
}

const Backend kernel_backend = {
    k_stat, k_read, k_write, k_truncate, k_create, k_unlink, k_mkdir, k_rmdir,
    k_rename, k_readdir, k_con_read, k_con_write, k_cur_pid, k_pid_alive,
    k_exit, k_kill, k_yield,
    k_exec, k_wait, k_brk,
    k_alloc, k_free,
    nullptr,
    k_cur_uid, k_cur_gid,
    k_mmap, k_munmap, k_arch_prctl,
};

} // namespace

void init_kernel() { init(&kernel_backend); }

void set_console_output(void (*print)(const char* text)) { console_print = print; }

} // namespace posix
