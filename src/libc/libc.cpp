// Zanop user-space libc: syscall wrappers, heap, memory and string functions.

#include "libc.h"

extern "C" {
int errno = 0;
}

namespace {

constexpr unsigned long SYS_read = 0;
constexpr unsigned long SYS_write = 1;
constexpr unsigned long SYS_open = 2;
constexpr unsigned long SYS_close = 3;
constexpr unsigned long SYS_lseek = 8;
constexpr unsigned long SYS_brk = 12;
constexpr unsigned long SYS_access = 21;
constexpr unsigned long SYS_dup = 32;
constexpr unsigned long SYS_dup2 = 33;
constexpr unsigned long SYS_getpid = 39;
constexpr unsigned long SYS_getppid = 110;
constexpr unsigned long SYS_exit = 60;
constexpr unsigned long SYS_wait4 = 61;
constexpr unsigned long SYS_execve = 59;
constexpr unsigned long SYS_unlink = 87;
constexpr unsigned long SYS_mkdir = 83;
constexpr unsigned long SYS_rmdir = 84;
constexpr unsigned long SYS_rename = 82;
constexpr unsigned long SYS_getcwd = 79;
constexpr unsigned long SYS_chdir = 80;
constexpr unsigned long SYS_ftruncate = 77;
constexpr unsigned long SYS_umask = 95;
constexpr unsigned long SYS_getuid = 102;
constexpr unsigned long SYS_getgid = 104;

long sys_call0(unsigned long n) {
    long ret;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(n) : "rcx", "r11", "memory");
    return ret;
}

long sys_call1(unsigned long n, unsigned long a) {
    long ret;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(n), "D"(a) : "rcx", "r11", "memory");
    return ret;
}

long sys_call2(unsigned long n, unsigned long a, unsigned long b) {
    long ret;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(n), "D"(a), "S"(b) : "rcx", "r11", "memory");
    return ret;
}

long sys_call3(unsigned long n, unsigned long a, unsigned long b, unsigned long c) {
    long ret;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(n), "D"(a), "S"(b), "d"(c)
                     : "rcx", "r11", "memory");
    return ret;
}

long sys_call4(unsigned long n, unsigned long a, unsigned long b,
               unsigned long c, unsigned long d) {
    long ret;
    register unsigned long r10 __asm__("r10") = d;
    __asm__ volatile("syscall" : "=a"(ret)
                     : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10)
                     : "rcx", "r11", "memory");
    return ret;
}

long translate_error(long result) {
    if (result < 0 && result >= -4095) {
        errno = static_cast<int>(-result);
        return -1;
    }
    return result;
}

unsigned long brk_syscall(unsigned long address) {
    return static_cast<unsigned long>(sys_call1(SYS_brk, address));
}

constexpr size_t ALIGNMENT = 16;
constexpr uint64_t BLOCK_MAGIC = 0x5A414E4F50424C4BULL;

struct alignas(ALIGNMENT) Block {
    size_t size;
    Block* previous;
    Block* next;
    uint64_t magic;
    bool available;
};

static_assert(sizeof(Block) % ALIGNMENT == 0, "heap blocks must stay aligned");

unsigned long heap_start = 0;
unsigned long heap_break = 0;
Block* first_block = nullptr;
Block* last_block = nullptr;

bool add_overflow(unsigned long a, unsigned long b, unsigned long& result) {
    result = a + b;
    return result < a;
}

size_t aligned_size(size_t size) {
    if (size > static_cast<size_t>(-1) - (ALIGNMENT - 1)) return 0;
    return (size + ALIGNMENT - 1) & ~(ALIGNMENT - 1);
}

bool heap_init() {
    if (heap_start != 0) return true;
    const unsigned long current = brk_syscall(0);
    if (current == 0 || current == static_cast<unsigned long>(-1)) {
        errno = ENOMEM;
        return false;
    }

    const unsigned long aligned = (current + ALIGNMENT - 1) & ~(ALIGNMENT - 1);
    if (aligned < current || (aligned != current && brk_syscall(aligned) != aligned)) {
        errno = ENOMEM;
        return false;
    }
    heap_start = heap_break = aligned;
    return true;
}

bool extend_heap(size_t bytes) {
    unsigned long target;
    if (add_overflow(heap_break, static_cast<unsigned long>(bytes), target)) {
        errno = ENOMEM;
        return false;
    }
    if (brk_syscall(target) != target) {
        errno = ENOMEM;
        return false;
    }
    heap_break = target;
    return true;
}

void split_block(Block* block, size_t size) {
    if (block->size <= sizeof(Block) + ALIGNMENT ||
        size > block->size - sizeof(Block) - ALIGNMENT)
        return;
    auto* remainder = reinterpret_cast<Block*>(
        reinterpret_cast<unsigned char*>(block + 1) + size);
    remainder->size = block->size - size - sizeof(Block);
    remainder->previous = block;
    remainder->next = block->next;
    remainder->magic = BLOCK_MAGIC;
    remainder->available = true;
    if (remainder->next) remainder->next->previous = remainder;
    else last_block = remainder;
    block->next = remainder;
    block->size = size;
}

void merge_with_next(Block* block) {
    Block* next = block->next;
    if (!next || !next->available ||
        reinterpret_cast<unsigned char*>(block + 1) + block->size !=
            reinterpret_cast<unsigned char*>(next))
        return;
    block->size += sizeof(Block) + next->size;
    block->next = next->next;
    if (block->next) block->next->previous = block;
    else last_block = block;
    next->magic = 0;
}

} // namespace

long read(int fd, void* buffer, unsigned long count) {
    return translate_error(sys_call3(SYS_read, static_cast<unsigned long>(fd),
                                     reinterpret_cast<unsigned long>(buffer), count));
}

long write(int fd, const void* buffer, unsigned long count) {
    return translate_error(sys_call3(SYS_write, static_cast<unsigned long>(fd),
                                     reinterpret_cast<unsigned long>(buffer), count));
}

int open(const char* path, int flags, ...) {
    unsigned long mode = 0;
    if (flags & O_CREAT) {
        __builtin_va_list args;
        __builtin_va_start(args, flags);
        mode = static_cast<unsigned long>(__builtin_va_arg(args, int));
        __builtin_va_end(args);
    }
    return static_cast<int>(translate_error(sys_call3(
        SYS_open, reinterpret_cast<unsigned long>(path),
        static_cast<unsigned long>(flags), mode)));
}

int close(int fd) {
    return static_cast<int>(translate_error(sys_call1(SYS_close, static_cast<unsigned long>(fd))));
}

int getpid(void) {
    return static_cast<int>(translate_error(sys_call0(SYS_getpid)));
}

int getppid(void) {
    return static_cast<int>(translate_error(sys_call0(SYS_getppid)));
}

int execve(const char* path, char* const argv[], char* const envp[]) {
    return static_cast<int>(translate_error(sys_call3(
        SYS_execve, reinterpret_cast<unsigned long>(path),
        reinterpret_cast<unsigned long>(argv), reinterpret_cast<unsigned long>(envp))));
}

int wait(int* status) {
    return static_cast<int>(translate_error(sys_call4(
        SYS_wait4, static_cast<unsigned long>(-1),
        reinterpret_cast<unsigned long>(status), 0, 0)));
}

long lseek(int fd, long offset, int whence) {
    return translate_error(sys_call3(SYS_lseek, static_cast<unsigned long>(fd),
                                     static_cast<unsigned long>(offset),
                                     static_cast<unsigned long>(whence)));
}

int unlink(const char* path) {
    return static_cast<int>(translate_error(sys_call1(
        SYS_unlink, reinterpret_cast<unsigned long>(path))));
}

int chdir(const char* path) {
    return static_cast<int>(translate_error(sys_call1(
        SYS_chdir, reinterpret_cast<unsigned long>(path))));
}

char* getcwd(char* buffer, size_t size) {
    const long result = translate_error(sys_call2(
        SYS_getcwd, reinterpret_cast<unsigned long>(buffer), size));
    return result < 0 ? nullptr : buffer;
}

int dup(int fd) {
    return static_cast<int>(translate_error(sys_call1(SYS_dup, static_cast<unsigned long>(fd))));
}

int dup2(int oldfd, int newfd) {
    return static_cast<int>(translate_error(sys_call2(
        SYS_dup2, static_cast<unsigned long>(oldfd), static_cast<unsigned long>(newfd))));
}

int access(const char* path, int mode) {
    return static_cast<int>(translate_error(sys_call2(
        SYS_access, reinterpret_cast<unsigned long>(path), static_cast<unsigned long>(mode))));
}

int mkdir(const char* path, unsigned mode) {
    return static_cast<int>(translate_error(sys_call2(
        SYS_mkdir, reinterpret_cast<unsigned long>(path), mode)));
}

int rmdir(const char* path) {
    return static_cast<int>(translate_error(sys_call1(
        SYS_rmdir, reinterpret_cast<unsigned long>(path))));
}

int rename(const char* oldpath, const char* newpath) {
    return static_cast<int>(translate_error(sys_call2(
        SYS_rename, reinterpret_cast<unsigned long>(oldpath),
        reinterpret_cast<unsigned long>(newpath))));
}

int ftruncate(int fd, long length) {
    return static_cast<int>(translate_error(sys_call2(
        SYS_ftruncate, static_cast<unsigned long>(fd), static_cast<unsigned long>(length))));
}

unsigned int umask(unsigned int mask) {
    return static_cast<unsigned int>(translate_error(sys_call1(SYS_umask, mask)));
}

unsigned int getuid(void) {
    return static_cast<unsigned int>(translate_error(sys_call0(SYS_getuid)));
}

unsigned int getgid(void) {
    return static_cast<unsigned int>(translate_error(sys_call0(SYS_getgid)));
}

void exit(int status) {
    sys_call1(SYS_exit, static_cast<unsigned long>(status));
    for (;;) __asm__ volatile("hlt");
}

void* sbrk(long increment) {
    if (!heap_init()) return reinterpret_cast<void*>(-1);
    const unsigned long old = heap_break;
    unsigned long target;
    if (increment >= 0) {
        if (add_overflow(old, static_cast<unsigned long>(increment), target)) {
            errno = ENOMEM;
            return reinterpret_cast<void*>(-1);
        }
    } else {
        const unsigned long amount = 0UL - static_cast<unsigned long>(increment);
        if (amount > old - heap_start) {
            errno = ENOMEM;
            return reinterpret_cast<void*>(-1);
        }
        target = old - amount;
    }
    if (target != old && brk_syscall(target) != target) {
        errno = ENOMEM;
        return reinterpret_cast<void*>(-1);
    }
    heap_break = target;
    if (target < old) {
        first_block = last_block = nullptr;
    }
    return reinterpret_cast<void*>(old);
}

void* malloc(size_t size) {
    if (!heap_init()) return nullptr;
    if (size == 0) size = 1;
    const size_t wanted = aligned_size(size);
    if (wanted == 0) {
        errno = ENOMEM;
        return nullptr;
    }

    for (Block* block = first_block; block; block = block->next) {
        if (block->available && block->size >= wanted) {
            split_block(block, wanted);
            block->available = false;
            return block + 1;
        }
    }

    unsigned long required;
    if (add_overflow(static_cast<unsigned long>(sizeof(Block)),
                     static_cast<unsigned long>(wanted), required) ||
        heap_break % ALIGNMENT != 0 || !extend_heap(static_cast<size_t>(required)))
        return nullptr;

    auto* block = reinterpret_cast<Block*>(heap_break - required);
    block->size = wanted;
    block->previous = last_block;
    block->next = nullptr;
    block->magic = BLOCK_MAGIC;
    block->available = false;
    if (last_block) last_block->next = block;
    else first_block = block;
    last_block = block;
    return block + 1;
}

void free(void* ptr) {
    if (!ptr) return;
    Block* block = first_block;
    while (block && block + 1 != ptr) block = block->next;
    if (!block || block->magic != BLOCK_MAGIC || block->available) return;
    block->available = true;
    if (block->next && block->next->available) merge_with_next(block);
    if (block->previous && block->previous->available) {
        block = block->previous;
        merge_with_next(block);
    }
}

void* calloc(size_t count, size_t size) {
    if (size != 0 && count > static_cast<size_t>(-1) / size) {
        errno = ENOMEM;
        return nullptr;
    }
    const size_t total = count * size;
    auto* result = static_cast<unsigned char*>(malloc(total));
    if (result) for (size_t i = 0; i < total; ++i) result[i] = 0;
    return result;
}

void* realloc(void* ptr, size_t size) {
    if (!ptr) return malloc(size);
    if (size == 0) {
        free(ptr);
        return nullptr;
    }

    Block* block = first_block;
    while (block && block + 1 != ptr) block = block->next;
    if (!block || block->magic != BLOCK_MAGIC || block->available) {
        errno = EINVAL;
        return nullptr;
    }

    const size_t wanted = aligned_size(size);
    if (wanted == 0) {
        errno = ENOMEM;
        return nullptr;
    }
    if (block->size >= wanted) {
        split_block(block, wanted);
        return ptr;
    }
    if (block == last_block) {
        const size_t additional = wanted - block->size;
        if (extend_heap(additional)) {
            block->size = wanted;
            return ptr;
        }
    } else if (block->next && block->next->available &&
               reinterpret_cast<unsigned char*>(block + 1) + block->size ==
                   reinterpret_cast<unsigned char*>(block->next)) {
        merge_with_next(block);
        if (block->size >= wanted) {
            split_block(block, wanted);
            block->available = false;
            return ptr;
        }
    }

    void* fresh = malloc(size);
    if (!fresh) return nullptr;
    const size_t copy_size = block->size < size ? block->size : size;
    auto* to = static_cast<unsigned char*>(fresh);
    const auto* from = static_cast<const unsigned char*>(ptr);
    for (size_t i = 0; i < copy_size; ++i) to[i] = from[i];
    free(ptr);
    return fresh;
}

void* memcpy(void* dest, const void* src, size_t n) {
    auto* d = static_cast<unsigned char*>(dest);
    const auto* s = static_cast<const unsigned char*>(src);
    for (size_t i = 0; i < n; ++i) d[i] = s[i];
    return dest;
}

void* memmove(void* dest, const void* src, size_t n) {
    auto* d = static_cast<unsigned char*>(dest);
    const auto* s = static_cast<const unsigned char*>(src);
    if (reinterpret_cast<uintptr_t>(d) <= reinterpret_cast<uintptr_t>(s)) {
        for (size_t i = 0; i < n; ++i) d[i] = s[i];
    } else {
        while (n != 0) {
            --n;
            d[n] = s[n];
        }
    }
    return dest;
}

void* memset(void* dest, int value, size_t n) {
    auto* d = static_cast<unsigned char*>(dest);
    for (size_t i = 0; i < n; ++i) d[i] = static_cast<unsigned char>(value);
    return dest;
}

int memcmp(const void* a, const void* b, size_t n) {
    const auto* x = static_cast<const unsigned char*>(a);
    const auto* y = static_cast<const unsigned char*>(b);
    for (size_t i = 0; i < n; ++i)
        if (x[i] != y[i]) return x[i] < y[i] ? -1 : 1;
    return 0;
}

size_t strlen(const char* s) {
    size_t n = 0;
    while (s[n]) ++n;
    return n;
}

size_t strnlen(const char* s, size_t maxlen) {
    size_t n = 0;
    while (n < maxlen && s[n]) ++n;
    return n;
}

int strcmp(const char* a, const char* b) {
    while (*a && *a == *b) { ++a; ++b; }
    return static_cast<unsigned char>(*a) - static_cast<unsigned char>(*b);
}

int strncmp(const char* a, const char* b, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        const unsigned char x = static_cast<unsigned char>(a[i]);
        const unsigned char y = static_cast<unsigned char>(b[i]);
        if (x != y || x == 0) return x - y;
    }
    return 0;
}

char* strcpy(char* dest, const char* src) {
    char* result = dest;
    while ((*dest++ = *src++)) {}
    return result;
}

char* strncpy(char* dest, const char* src, size_t n) {
    char* result = dest;
    size_t i = 0;
    while (i < n && src[i]) {
        dest[i] = src[i];
        ++i;
    }
    while (i < n) dest[i++] = '\0';
    return result;
}

char* strcat(char* dest, const char* src) {
    char* result = dest;
    while (*dest) ++dest;
    while ((*dest++ = *src++)) {}
    return result;
}

char* strchr(const char* s, int c) {
    const char target = static_cast<char>(c);
    for (;;) {
        if (*s == target) return const_cast<char*>(s);
        if (*s == '\0') return nullptr;
        ++s;
    }
}

char* strrchr(const char* s, int c) {
    const char target = static_cast<char>(c);
    const char* found = nullptr;
    do {
        if (*s == target) found = s;
    } while (*s++ != '\0');
    return const_cast<char*>(found);
}

char* strstr(const char* haystack, const char* needle) {
    if (*needle == '\0') return const_cast<char*>(haystack);
    for (; *haystack; ++haystack) {
        size_t i = 0;
        while (needle[i] && haystack[i] == needle[i]) ++i;
        if (needle[i] == '\0') return const_cast<char*>(haystack);
    }
    return nullptr;
}

long strtol(const char* s, char** endptr, int base) {
    const char* start = s;
    while (*s == ' ' || (*s >= '\t' && *s <= '\r')) ++s;
    bool negative = false;
    if (*s == '-' || *s == '+') {
        negative = *s == '-';
        ++s;
    }
    if (base != 0 && (base < 2 || base > 36)) {
        errno = EINVAL;
        if (endptr) *endptr = const_cast<char*>(start);
        return 0;
    }
    if ((base == 0 || base == 16) && s[0] == '0' &&
        (s[1] == 'x' || s[1] == 'X') &&
        ((s[2] >= '0' && s[2] <= '9') ||
         (s[2] >= 'a' && s[2] <= 'f') ||
         (s[2] >= 'A' && s[2] <= 'F'))) {
        base = 16;
        s += 2;
    } else if (base == 0) {
        base = s[0] == '0' ? 8 : 10;
    }

    const unsigned long limit = negative
        ? static_cast<unsigned long>(__LONG_MAX__) + 1UL
        : static_cast<unsigned long>(__LONG_MAX__);
    unsigned long value = 0;
    bool any = false;
    bool overflow = false;
    for (;;) {
        unsigned digit;
        if (*s >= '0' && *s <= '9') digit = static_cast<unsigned>(*s - '0');
        else if (*s >= 'a' && *s <= 'z') digit = static_cast<unsigned>(*s - 'a' + 10);
        else if (*s >= 'A' && *s <= 'Z') digit = static_cast<unsigned>(*s - 'A' + 10);
        else break;
        if (digit >= static_cast<unsigned>(base)) break;
        any = true;
        if (value > (limit - digit) / static_cast<unsigned>(base)) overflow = true;
        else if (!overflow) value = value * static_cast<unsigned>(base) + digit;
        ++s;
    }
    if (endptr) *endptr = const_cast<char*>(any ? s : start);
    if (!any) return 0;
    if (overflow) {
        errno = ERANGE;
        return negative ? (-__LONG_MAX__ - 1L) : __LONG_MAX__;
    }
    if (negative) {
        if (value == static_cast<unsigned long>(__LONG_MAX__) + 1UL)
            return -__LONG_MAX__ - 1L;
        return -static_cast<long>(value);
    }
    return static_cast<long>(value);
}

int atoi(const char* s) {
    return static_cast<int>(strtol(s, nullptr, 10));
}

int abs(int value) {
    return value < 0 ? -value : value;
}

void abort(void) {
    static const char message[] = "abort()\n";
    write(2, message, sizeof(message) - 1);
    exit(134);
}
