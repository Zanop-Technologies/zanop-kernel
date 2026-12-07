// Zanop user-space libc, stdio: printf family over the write() syscall.
//
// Supports %s %c %d %i %u %x %p %% with 'l'/'ll' length modifiers and a
// simple zero-pad width (%04d). Output goes to fd 1 (or the given fd).

#include "libc.h"

namespace {

int emit_fd = 1;

void emit(char c) {
    write(emit_fd, &c, 1);
}

void emit_str(const char* s) {
    while (*s) emit(*s++);
}

void emit_unsigned(unsigned long long value, unsigned base, bool upper,
                   int width, char pad) {
    char digits[24];
    const char* table = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    int n = 0;
    if (value == 0) digits[n++] = '0';
    while (value) {
        digits[n++] = table[value % base];
        value /= base;
    }
    for (int i = 0; i < width - n; ++i) emit(pad);
    while (n) emit(digits[--n]);
}

void emit_signed(long long value, int width, char pad) {
    if (value < 0) {
        emit('-');
        emit_unsigned(static_cast<unsigned long long>(-value), 10, false, width, pad);
    } else {
        emit_unsigned(static_cast<unsigned long long>(value), 10, false, width, pad);
    }
}

void emit_pointer(void* p) {
    emit_str("0x");
    emit_unsigned(reinterpret_cast<unsigned long long>(p), 16, false, 16, '0');
}

int vprintf_fd(int fd, const char* fmt, __builtin_va_list args) {
    emit_fd = fd;
    int written = 0;
    for (; *fmt; ++fmt) {
        if (*fmt != '%') { emit(*fmt); ++written; continue; }

        ++fmt;
        // Flags: '0' padding then a decimal width.
        char pad = ' ';
        if (*fmt == '0') { pad = '0'; ++fmt; }
        int width = 0;
        while (*fmt >= '0' && *fmt <= '9') {
            width = width * 10 + (*fmt - '0');
            ++fmt;
        }
        // Length modifier.
        int longs = 0;
        while (*fmt == 'l') { ++longs; ++fmt; }
        if (*fmt == 'z') { longs = 2; ++fmt; }

        switch (*fmt) {
        case 's': {
            const char* s = __builtin_va_arg(args, const char*);
            emit_str(s ? s : "(null)");
            break;
        }
        case 'c': {
            const int c = __builtin_va_arg(args, int);
            emit(static_cast<char>(c));
            break;
        }
        case 'd':
        case 'i': {
            const long long v = longs == 0
                ? __builtin_va_arg(args, int)
                : longs == 1 ? __builtin_va_arg(args, long)
                             : __builtin_va_arg(args, long long);
            emit_signed(v, width, pad);
            break;
        }
        case 'u': {
            const unsigned long long v = longs == 0
                ? __builtin_va_arg(args, unsigned int)
                : longs == 1 ? __builtin_va_arg(args, unsigned long)
                             : __builtin_va_arg(args, unsigned long long);
            emit_unsigned(v, 10, false, width, pad);
            break;
        }
        case 'x':
        case 'X': {
            const unsigned long long v = longs == 0
                ? __builtin_va_arg(args, unsigned int)
                : longs == 1 ? __builtin_va_arg(args, unsigned long)
                             : __builtin_va_arg(args, unsigned long long);
            emit_unsigned(v, 16, *fmt == 'X', width, pad);
            break;
        }
        case 'p':
            emit_pointer(__builtin_va_arg(args, void*));
            break;
        case '%':
            emit('%');
            break;
        default:
            emit('%');
            emit(*fmt);
            break;
        }
        // Written count: callers who need it read the return value; count
        // each converted spec loosely as one character plus its width.
        ++written;
        (void)0;
    }
    return written;
}

} // namespace

extern "C" int vfdprintf(int fd, const char* fmt, __builtin_va_list args) {
    return vprintf_fd(fd, fmt, args);
}

int printf(const char* fmt, ...) {
    __builtin_va_list args;
    __builtin_va_start(args, fmt);
    const int n = vprintf_fd(1, fmt, args);
    __builtin_va_end(args);
    return n;
}

int putchar(int c) {
    const char ch = static_cast<char>(c);
    write(1, &ch, 1);
    return c;
}

int puts(const char* s) {
    emit_fd = 1;
    emit_str(s);
    emit('\n');
    return 0;
}

int getchar(void) {
    char c = 0;
    for (;;) {
        const long n = read(0, &c, 1);
        if (n == 1) return static_cast<unsigned char>(c);
        if (n < 0) return -1;
    }
}
