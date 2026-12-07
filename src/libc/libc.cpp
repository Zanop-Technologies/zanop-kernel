// Zanop user-space libc: syscall wrappers, heap, strings, stdio.
//
// Freestanding (no compiler libc), linked into ring-3 programs. See libc.h
// for the public surface and crt0.asm for the process-start ABI.

#include "libc.h"

// ---- Linux x86-64 syscall numbers (must match posix_types.hpp nr::) ----
namespace {
constexpr unsigned long SYS_read     = 0;
constexpr unsigned long SYS_write    = 1;
constexpr unsigned long SYS_open     = 2;
constexpr unsigned long SYS_close    = 3;
constexpr unsigned long SYS_brk      = 12;
constexpr unsigned long SYS_getpid   = 39;
constexpr unsigned long SYS_exit     = 60;
constexpr unsigned long SYS_wait4    = 61;
constexpr unsigned long SYS_execve   = 59;
} // namespace

static inline long sys_call0(unsigned long n) {
    long ret;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(n) : "rcx", "r11", "memory");
    return ret;
}

static inline long sys_call1(unsigned long n, unsigned long a) {
    long ret;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(n), "D"(a) : "rcx", "r11", "memory");
    return ret;
}

static inline long sys_call2(unsigned long n, unsigned long a, unsigned long b) {
    long ret;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(n), "D"(a), "S"(b) : "rcx", "r11", "memory");
    return ret;
}

static inline long sys_call3(unsigned long n, unsigned long a, unsigned long b,
                             unsigned long c) {
    long ret;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(n), "D"(a), "S"(b), "d"(c)
                     : "rcx", "r11", "memory");
    return ret;
}

static inline long sys_call4(unsigned long n, unsigned long a, unsigned long b,
                             unsigned long c, unsigned long d) {
    long ret;
    register unsigned long r10 __asm__("r10") = d;
    __asm__ volatile("syscall" : "=a"(ret)
                     : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10)
                     : "rcx", "r11", "memory");
    return ret;
}

// ---- unistd -----------------------------------------------------------------

long read(int fd, void* buf, unsigned long count) {
    return sys_call3(SYS_read, static_cast<unsigned long>(fd),
                     reinterpret_cast<unsigned long>(buf), count);
}

long write(int fd, const void* buf, unsigned long count) {
    return sys_call3(SYS_write, static_cast<unsigned long>(fd),
                     reinterpret_cast<unsigned long>(buf), count);
}

int open(const char* path, int flags, int mode) {
    return static_cast<int>(sys_call3(SYS_open,
                                      reinterpret_cast<unsigned long>(path),
                                      static_cast<unsigned long>(flags),
                                      static_cast<unsigned long>(mode)));
}

int close(int fd) {
    return static_cast<int>(sys_call1(SYS_close, static_cast<unsigned long>(fd)));
}

int getpid(void) {
    return static_cast<int>(sys_call0(SYS_getpid));
}

int execve(const char* path, char* const argv[], char* const envp[]) {
    return static_cast<int>(sys_call3(SYS_execve,
                                      reinterpret_cast<unsigned long>(path),
                                      reinterpret_cast<unsigned long>(argv),
                                      reinterpret_cast<unsigned long>(envp)));
}

int wait(int* status) {
    return static_cast<int>(sys_call4(SYS_wait4, static_cast<unsigned long>(-1),
                                      reinterpret_cast<unsigned long>(status),
                                      0, 0));
}

// The kernel's BRK syscall takes the absolute break and returns the resulting
// break (0 on failure). Query with 0.
static unsigned long brk_syscall(unsigned long address) {
    return static_cast<unsigned long>(sys_call1(SYS_brk, address));
}

void exit(int status) {
    sys_call1(SYS_exit, static_cast<unsigned long>(status));
    for (;;) __asm__ volatile("hlt");
}

// ---- heap -------------------------------------------------------------------

namespace {

constexpr unsigned long ALIGN_MASK = 15;
constexpr size_t HEADER_SIZE = 16;
constexpr size_t MAGIC = 0x5A4F414E;

struct BlockHeader {
    size_t magic_and_size;   // MAGIC in the high 32 bits, size in the low
};

unsigned long heap_base = 0;   // first heap byte (page-aligned)
unsigned long heap_brk  = 0;   // break as known by the allocator

bool heap_init() {
    if (heap_base != 0) return true;
    const unsigned long current = brk_syscall(0);
    if (current == 0 || current == static_cast<unsigned long>(-1)) return false;
    heap_base = (current + 0xFFF) & ~0xFFUL;   // skip a page: low accesses fault
    heap_brk = heap_base;
    return true;
}

bool heap_extend(unsigned long bytes) {
    const unsigned long want = (heap_brk + bytes + 0xFFF) & ~0xFFUL;
    const unsigned long got = brk_syscall(want);
    if (got == 0 || got < want) return false;
    heap_brk = got;
    return true;
}

} // namespace

void* sbrk(long increment) {
    if (!heap_init()) return reinterpret_cast<void*>(-1);
    if (increment == 0) return reinterpret_cast<void*>(heap_brk);
    const unsigned long old = heap_brk;
    const unsigned long target = old + static_cast<unsigned long>(increment);
    const unsigned long got = brk_syscall(target);
    if (got == 0 || got < target) return reinterpret_cast<void*>(-1);
    heap_brk = got;
    return reinterpret_cast<void*>(old);
}

void* malloc(size_t size) {
    if (size == 0) size = 1;
    if (!heap_init()) return nullptr;
    const size_t aligned = (size + ALIGN_MASK) & ~ALIGN_MASK;
    // Bump allocation: every malloc extends the break. Freed blocks are not
    // reclaimed (free is a no-op), which is honest for a minimal libc and
    // keeps the kernel's page-granular brk cheap.
    if (!heap_extend(aligned + HEADER_SIZE)) return nullptr;
    BlockHeader* h = reinterpret_cast<BlockHeader*>(heap_brk - aligned - HEADER_SIZE);
    h->magic_and_size = (MAGIC << 32) | aligned;
    return reinterpret_cast<unsigned char*>(h) + HEADER_SIZE;
}

void free(void*) {}

void* calloc(size_t count, size_t size) {
    const size_t total = count * size;
    void* p = malloc(total);
    if (p) memset(p, 0, total);
    return p;
}

void* realloc(void* ptr, size_t size) {
    if (!ptr) return malloc(size);
    BlockHeader* h = reinterpret_cast<BlockHeader*>(
        static_cast<unsigned char*>(ptr) - HEADER_SIZE);
    if ((h->magic_and_size >> 32) != MAGIC) return nullptr;
    void* fresh = malloc(size);
    if (!fresh) return nullptr;
    const size_t old = h->magic_and_size & 0xFFFFFFFF;
    memcpy(fresh, ptr, old < size ? old : size);
    return fresh;
}

// ---- string -----------------------------------------------------------------

size_t strlen(const char* s) {
    size_t n = 0;
    while (s[n]) ++n;
    return n;
}

int strcmp(const char* a, const char* b) {
    while (*a && *a == *b) { ++a; ++b; }
    return static_cast<unsigned char>(*a) - static_cast<unsigned char>(*b);
}

void* memcpy(void* dest, const void* src, size_t n) {
    auto* d = static_cast<unsigned char*>(dest);
    const auto* s = static_cast<const unsigned char*>(src);
    for (size_t i = 0; i < n; ++i) d[i] = s[i];
    return dest;
}

void* memset(void* dest, int c, size_t n) {
    auto* d = static_cast<unsigned char*>(dest);
    for (size_t i = 0; i < n; ++i) d[i] = static_cast<unsigned char>(c);
    return dest;
}

char* strcpy(char* dest, const char* src) {
    char* d = dest;
    while ((*d++ = *src++)) {}
    return dest;
}

int atoi(const char* s) {
    int result = 0;
    bool negative = false;
    while (*s == ' ' || *s == '\t') ++s;
    if (*s == '-') { negative = true; ++s; }
    else if (*s == '+') ++s;
    while (*s >= '0' && *s <= '9') {
        result = result * 10 + (*s - '0');
        ++s;
    }
    return negative ? -result : result;
}

void abort(void) {
    static const char msg[] = "abort()\n";
    write(2, msg, sizeof(msg) - 1);
    exit(134);
}
