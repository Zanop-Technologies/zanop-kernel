// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- FreeBSD network-driver compatibility layer (see
// LICENSES/exempt/BSD-drivers-exception.txt). Original to Zanop; may be
// redistributed under BSD-3-Clause instead of the kernel's AGPL-3.0.

// Bounded formatted output for drivers (snprintf/sprintf), independent of
// the serial console: %c %s %d %i %u %x %X %o %p %% with the - and 0 flags,
// a field width, a precision for %s and the h/hh/l/ll/z length modifiers.

#include "libkern.hpp"

int mp_ncpus = 1;
int mp_maxid = 0;

namespace freebsd {

int bootverbose = 0;

namespace {

struct Out {
    char*  buf;
    size_t size;   // capacity including the NUL
    size_t pos;    // characters produced (may exceed capacity)

    void put(char c) {
        if (size != 0 && pos + 1 < size) buf[pos] = c;
        ++pos;
    }
};

void emit_padded(Out& o, const char* body, int len, int width, bool left, char pad) {
    const int fill = width > len ? width - len : 0;
    if (!left) for (int i = 0; i < fill; ++i) o.put(pad);
    for (int i = 0; i < len; ++i) o.put(body[i]);
    if (left) for (int i = 0; i < fill; ++i) o.put(' ');
}

} // anonymous namespace

int vsnprintf(char* buf, size_t size, const char* fmt, __builtin_va_list ap) {
    Out o{buf, size, 0};

    for (; *fmt != '\0'; ++fmt) {
        if (*fmt != '%') { o.put(*fmt); continue; }
        ++fmt;

        bool left = false, zero = false, alt = false, plus = false;
        for (;; ++fmt) {
            if (*fmt == '-') left = true;
            else if (*fmt == '0') zero = true;
            else if (*fmt == '#') alt = true;
            else if (*fmt == '+') plus = true;
            else if (*fmt == ' ') {}
            else break;
        }
        int width = 0;
        if (*fmt == '*') { width = __builtin_va_arg(ap, int); ++fmt;
                           if (width < 0) { left = true; width = -width; } }
        else while (*fmt >= '0' && *fmt <= '9') { width = width * 10 + (*fmt - '0'); ++fmt; }
        int prec = -1;
        if (*fmt == '.') {
            ++fmt; prec = 0;
            if (*fmt == '*') { prec = __builtin_va_arg(ap, int); ++fmt; }
            else while (*fmt >= '0' && *fmt <= '9') { prec = prec * 10 + (*fmt - '0'); ++fmt; }
        }
        int length = 0;                       // -2 hh, -1 h, 0 int, 1 l, 2 ll
        if (*fmt == 'h') { ++fmt; length = -1; if (*fmt == 'h') { ++fmt; length = -2; } }
        else if (*fmt == 'l') { ++fmt; length = 1; if (*fmt == 'l') { ++fmt; length = 2; } }
        else if (*fmt == 'z' || *fmt == 'j' || *fmt == 't') { ++fmt; length = 1; }

        char tmp[72];
        switch (*fmt) {
        case '%': o.put('%'); break;
        case 'c': {
            const char c = static_cast<char>(__builtin_va_arg(ap, int));
            emit_padded(o, &c, 1, width, left, ' ');
            break;
        }
        case 's': {
            const char* s = __builtin_va_arg(ap, const char*);
            if (s == nullptr) s = "(null)";
            int len = 0;
            while (s[len] != '\0' && (prec < 0 || len < prec)) ++len;
            emit_padded(o, s, len, width, left, ' ');
            break;
        }
        case 'd': case 'i': case 'u': case 'x': case 'X': case 'o': case 'p': {
            const bool is_signed = (*fmt == 'd' || *fmt == 'i');
            unsigned long long v;
            bool neg = false;
            if (*fmt == 'p') {
                v = reinterpret_cast<unsigned long>(__builtin_va_arg(ap, void*));
                alt = true;
            } else if (is_signed) {
                long long sv = length == 2 ? __builtin_va_arg(ap, long long)
                             : length == 1 ? __builtin_va_arg(ap, long)
                             : __builtin_va_arg(ap, int);
                if (length == -1) sv = static_cast<short>(sv);
                if (length == -2) sv = static_cast<signed char>(sv);
                neg = sv < 0;
                v = neg ? 0ull - static_cast<unsigned long long>(sv) : static_cast<unsigned long long>(sv);
            } else {
                v = length == 2 ? __builtin_va_arg(ap, unsigned long long)
                  : length == 1 ? __builtin_va_arg(ap, unsigned long)
                  : __builtin_va_arg(ap, unsigned int);
                if (length == -1) v = static_cast<unsigned short>(v);
                if (length == -2) v = static_cast<unsigned char>(v);
            }
            const unsigned base = (*fmt == 'x' || *fmt == 'X' || *fmt == 'p') ? 16u
                                : (*fmt == 'o') ? 8u : 10u;
            const char* digits = (*fmt == 'X') ? "0123456789ABCDEF" : "0123456789abcdef";
            char rev[24];
            int n = 0;
            if (v == 0) rev[n++] = '0';
            while (v != 0) { rev[n++] = digits[v % base]; v /= base; }
            if (prec >= 0) while (n < prec) rev[n++] = '0';

            char prefix[3];
            int plen = 0;
            if (neg) prefix[plen++] = '-';
            else if (is_signed && plus) prefix[plen++] = '+';
            if (alt && base == 16 && (n > 1 || rev[0] != '0' || *fmt == 'p')) {
                prefix[plen++] = '0'; prefix[plen++] = (*fmt == 'X') ? 'X' : 'x';
            }
            int len = 0;
            const bool zero_fill = zero && !left && prec < 0;
            if (zero_fill) {
                while (plen + n < width) rev[n++] = '0';
            }
            for (int i = 0; i < plen; ++i) tmp[len++] = prefix[i];
            while (n > 0) tmp[len++] = rev[--n];
            emit_padded(o, tmp, len, width, left, ' ');
            break;
        }
        default:
            o.put('%');
            if (*fmt != '\0') o.put(*fmt); else --fmt;
            break;
        }
    }

    if (size != 0) buf[o.pos < size ? o.pos : size - 1] = '\0';
    return static_cast<int>(o.pos);
}

int snprintf(char* buf, size_t size, const char* fmt, ...) {
    __builtin_va_list ap;
    __builtin_va_start(ap, fmt);
    const int n = vsnprintf(buf, size, fmt, ap);
    __builtin_va_end(ap);
    return n;
}

int sprintf(char* buf, const char* fmt, ...) {
    __builtin_va_list ap;
    __builtin_va_start(ap, fmt);
    const int n = vsnprintf(buf, 0x7fffffff, fmt, ap);
    __builtin_va_end(ap);
    return n;
}

} // namespace freebsd
