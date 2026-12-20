// Formatted output for the freestanding user-space libc.

#include "libc.h"

namespace {

struct Output {
    char* destination;
    size_t capacity;
    int fd;
    bool to_buffer;
    bool failed;
    size_t count;
    size_t buffered;
    char buffer[128];
};

void flush(Output& out) {
    if (out.to_buffer || out.buffered == 0 || out.failed) return;
    size_t sent = 0;
    while (sent < out.buffered) {
        const long n = write(out.fd, out.buffer + sent, out.buffered - sent);
        if (n <= 0) {
            out.failed = true;
            break;
        }
        sent += static_cast<size_t>(n);
    }
    out.buffered = 0;
}

void emit(Output& out, char c) {
    if (out.failed) return;
    if (out.count == static_cast<size_t>(__INT_MAX__)) {
        errno = EOVERFLOW;
        out.failed = true;
        return;
    }
    if (out.to_buffer) {
        if (out.capacity != 0 && out.count < out.capacity - 1)
            out.destination[out.count] = c;
    } else {
        out.buffer[out.buffered++] = c;
        if (out.buffered == sizeof(out.buffer)) flush(out);
    }
    ++out.count;
}

void repeat(Output& out, char c, int count) {
    while (count-- > 0) emit(out, c);
}

void emit_string(Output& out, const char* text, int length) {
    for (int i = 0; i < length; ++i) emit(out, text[i]);
}

int bounded_decimal(const char*& fmt) {
    int value = 0;
    while (*fmt >= '0' && *fmt <= '9') {
        const int digit = *fmt++ - '0';
        if (value > (__INT_MAX__ - digit) / 10) value = __INT_MAX__;
        else value = value * 10 + digit;
    }
    return value;
}

void emit_integer(Output& out, unsigned long long value, bool negative,
                  unsigned base, bool uppercase, bool alternate, bool plus,
                  bool space, bool left, bool zero, int width, int precision,
                  bool pointer) {
    char digits[64];
    const char* table = uppercase ? "0123456789ABCDEF" : "0123456789abcdef";
    int digit_count = 0;
    if (value != 0 || precision != 0) {
        do {
            digits[digit_count++] = table[value % base];
            value /= base;
        } while (value != 0);
    }

    char sign = '\0';
    if (negative) sign = '-';
    else if (plus) sign = '+';
    else if (space) sign = ' ';

    char prefix[2];
    int prefix_count = 0;
    if (pointer) {
        prefix[0] = '0';
        prefix[1] = 'x';
        prefix_count = 2;
    } else if (alternate && base == 16 && digit_count != 0) {
        prefix[0] = '0';
        prefix[1] = uppercase ? 'X' : 'x';
        prefix_count = 2;
    } else if (alternate && base == 8 &&
               (digit_count == 0 || digits[digit_count - 1] != '0')) {
        prefix[0] = '0';
        prefix_count = 1;
    }

    int zeroes = precision > digit_count ? precision - digit_count : 0;
    if (pointer && precision < 0 && digit_count < 16) zeroes = 16 - digit_count;
    const int content = (sign != '\0') + prefix_count + zeroes + digit_count;
    const int padding = width > content ? width - content : 0;
    if (!left && (!zero || precision >= 0)) repeat(out, ' ', padding);
    if (sign != '\0') emit(out, sign);
    emit_string(out, prefix, prefix_count);
    if (!left && zero && precision < 0) repeat(out, '0', padding);
    repeat(out, '0', zeroes);
    while (digit_count > 0) emit(out, digits[--digit_count]);
    if (left) repeat(out, ' ', padding);
}

int format(Output& out, const char* fmt, __builtin_va_list args) {
    while (*fmt) {
        if (*fmt != '%') {
            emit(out, *fmt++);
            continue;
        }
        ++fmt;
        if (*fmt == '%') {
            emit(out, *fmt++);
            continue;
        }

        bool left = false, plus = false, space = false, alternate = false, zero = false;
        bool flags = true;
        while (flags) {
            switch (*fmt) {
            case '-': left = true; ++fmt; break;
            case '+': plus = true; ++fmt; break;
            case ' ': space = true; ++fmt; break;
            case '#': alternate = true; ++fmt; break;
            case '0': zero = true; ++fmt; break;
            default: flags = false; break;
            }
        }

        int width = 0;
        if (*fmt == '*') {
            width = __builtin_va_arg(args, int);
            ++fmt;
            if (width < 0) {
                left = true;
                width = width == (-__INT_MAX__ - 1) ? __INT_MAX__ : -width;
            }
        } else {
            width = bounded_decimal(fmt);
        }

        int precision = -1;
        if (*fmt == '.') {
            ++fmt;
            precision = *fmt == '*' ? __builtin_va_arg(args, int) : bounded_decimal(fmt);
            if (*fmt == '*') ++fmt;
            if (precision < 0) precision = -1;
            else if (precision > __INT_MAX__ - 128) precision = __INT_MAX__ - 128;
        }

        enum class Length { None, HH, H, L, LL, Z, T, J } length = Length::None;
        if (*fmt == 'h') {
            ++fmt;
            length = *fmt == 'h' ? (++fmt, Length::HH) : Length::H;
        } else if (*fmt == 'l') {
            ++fmt;
            length = *fmt == 'l' ? (++fmt, Length::LL) : Length::L;
        } else if (*fmt == 'z') { ++fmt; length = Length::Z; }
        else if (*fmt == 't') { ++fmt; length = Length::T; }
        else if (*fmt == 'j') { ++fmt; length = Length::J; }

        const char conversion = *fmt ? *fmt++ : '\0';
        switch (conversion) {
        case 's': {
            const char* text = __builtin_va_arg(args, const char*);
            if (!text) text = "(null)";
            int n = 0;
            while (text[n] && (precision < 0 || n < precision)) ++n;
            const int padding = width > n ? width - n : 0;
            if (!left) repeat(out, ' ', padding);
            emit_string(out, text, n);
            if (left) repeat(out, ' ', padding);
            break;
        }
        case 'c': {
            const char c = static_cast<char>(__builtin_va_arg(args, int));
            const int padding = width > 1 ? width - 1 : 0;
            if (!left) repeat(out, ' ', padding);
            emit(out, c);
            if (left) repeat(out, ' ', padding);
            break;
        }
        case 'd':
        case 'i': {
            long long value;
            if (length == Length::L || length == Length::Z || length == Length::T)
                value = __builtin_va_arg(args, long);
            else if (length == Length::LL || length == Length::J)
                value = __builtin_va_arg(args, long long);
            else if (length == Length::H)
                value = static_cast<short>(__builtin_va_arg(args, int));
            else if (length == Length::HH)
                value = static_cast<signed char>(__builtin_va_arg(args, int));
            else
                value = __builtin_va_arg(args, int);
            const bool negative = value < 0;
            const unsigned long long magnitude = negative
                ? 0ULL - static_cast<unsigned long long>(value)
                : static_cast<unsigned long long>(value);
            emit_integer(out, magnitude, negative, 10, false, false, plus, space,
                         left, zero, width, precision, false);
            break;
        }
        case 'u':
        case 'o':
        case 'x':
        case 'X': {
            unsigned long long value;
            if (length == Length::L || length == Length::Z || length == Length::T)
                value = __builtin_va_arg(args, unsigned long);
            else if (length == Length::LL || length == Length::J)
                value = __builtin_va_arg(args, unsigned long long);
            else if (length == Length::H)
                value = static_cast<unsigned short>(__builtin_va_arg(args, unsigned int));
            else if (length == Length::HH)
                value = static_cast<unsigned char>(__builtin_va_arg(args, unsigned int));
            else
                value = __builtin_va_arg(args, unsigned int);
            const unsigned base = conversion == 'o' ? 8 :
                                  (conversion == 'x' || conversion == 'X') ? 16 : 10;
            emit_integer(out, value, false, base, conversion == 'X', alternate, false,
                         false, left, zero, width, precision, false);
            break;
        }
        case 'p':
            emit_integer(out, reinterpret_cast<unsigned long long>(
                             __builtin_va_arg(args, void*)), false, 16, false, false,
                         false, false, left, zero, width, precision, true);
            break;
        case 'n': {
            switch (length) {
            case Length::HH: * __builtin_va_arg(args, signed char*) = static_cast<signed char>(out.count); break;
            case Length::H: * __builtin_va_arg(args, short*) = static_cast<short>(out.count); break;
            case Length::L: * __builtin_va_arg(args, long*) = static_cast<long>(out.count); break;
            case Length::LL: * __builtin_va_arg(args, long long*) = static_cast<long long>(out.count); break;
            case Length::Z:
            case Length::T: * __builtin_va_arg(args, long*) = static_cast<long>(out.count); break;
            case Length::J: * __builtin_va_arg(args, long long*) = static_cast<long long>(out.count); break;
            default: * __builtin_va_arg(args, int*) = static_cast<int>(out.count); break;
            }
            break;
        }
        case 'f':
        case 'F':
        case 'e':
        case 'E':
        case 'g':
        case 'G':
        case 'a':
        case 'A':
            if (length == Length::L) (void)__builtin_va_arg(args, long double);
            else (void)__builtin_va_arg(args, double);
            emit(out, '%');
            emit(out, conversion);
            break;
        case '\0':
            emit(out, '%');
            break;
        default:
            emit(out, '%');
            emit(out, conversion);
            break;
        }
    }
    return out.failed ? -1 : static_cast<int>(out.count);
}

Output fd_output(int fd) {
    return {nullptr, 0, fd, false, false, 0, 0, {}};
}

Output buffer_output(char* destination, size_t capacity) {
    return {destination, capacity, -1, true, false, 0, 0, {}};
}

int finish(Output& out, int result) {
    if (!out.to_buffer) flush(out);
    if (out.to_buffer && out.capacity != 0)
        out.destination[out.count < out.capacity ? out.count : out.capacity - 1] = '\0';
    return out.failed ? -1 : result;
}

} // namespace

extern "C" int vfdprintf(int fd, const char* fmt, __builtin_va_list args) {
    Output out = fd_output(fd);
    return finish(out, format(out, fmt, args));
}

int vdprintf(int fd, const char* fmt, __builtin_va_list args) {
    return vfdprintf(fd, fmt, args);
}

int dprintf(int fd, const char* fmt, ...) {
    __builtin_va_list args;
    __builtin_va_start(args, fmt);
    const int result = vdprintf(fd, fmt, args);
    __builtin_va_end(args);
    return result;
}

int vprintf(const char* fmt, __builtin_va_list args) {
    return vdprintf(1, fmt, args);
}

int printf(const char* fmt, ...) {
    __builtin_va_list args;
    __builtin_va_start(args, fmt);
    const int result = vprintf(fmt, args);
    __builtin_va_end(args);
    return result;
}

int vsnprintf(char* destination, size_t size, const char* fmt, __builtin_va_list args) {
    Output out = buffer_output(destination, size);
    return finish(out, format(out, fmt, args));
}

int snprintf(char* destination, size_t size, const char* fmt, ...) {
    __builtin_va_list args;
    __builtin_va_start(args, fmt);
    const int result = vsnprintf(destination, size, fmt, args);
    __builtin_va_end(args);
    return result;
}

int putchar(int c) {
    const char ch = static_cast<char>(c);
    return write(1, &ch, 1) == 1 ? static_cast<unsigned char>(ch) : -1;
}

int puts(const char* s) {
    return printf("%s\n", s) < 0 ? -1 : 0;
}

int getchar(void) {
    char c = 0;
    for (;;) {
        const long n = read(0, &c, 1);
        if (n == 1) return static_cast<unsigned char>(c);
        if (n == 0) return -1;
        if (errno != EINTR) return -1;
    }
}
