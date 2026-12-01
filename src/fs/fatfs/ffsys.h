/* Freestanding glue for FatFs on Zanop OS.
 *
 * Upstream FatFs includes <string.h>/<stdlib.h>. This kernel is built
 * -ffreestanding -nostdlib, so map the handful of runtime functions FatFs
 * actually calls onto the implementations in src/types.hpp and the kernel
 * heap in src/memory/allocator.hpp.
 */
#ifndef FF_ZANOP_SYS_H
#define FF_ZANOP_SYS_H

/* FF_ZANOP_PORT must be defined BEFORE ff.h is included so its integer
 * type block skips <stdint.h> (whose uint64_t collides with the one in
 * types.hpp). The include order is enforced in ff.c: ffsys.h first. */
#define FF_ZANOP_PORT 1

#include "../../types.hpp"
#include "../../memory/allocator.hpp"

/* mem_ functions ---------------------------------------------------------- */
inline void* ff_memset(void* p, int v, size_t n) { return memset(p, v, n); }
inline void* ff_memcpy(void* d, const void* s, size_t n) { return memcpy(d, s, n); }
inline int ff_memcmp(const void* a, const void* b, size_t n) {
    const unsigned char* x = static_cast<const unsigned char*>(a);
    const unsigned char* y = static_cast<const unsigned char*>(b);
    for (size_t i = 0; i < n; ++i) {
        if (x[i] != y[i]) return x[i] < y[i] ? -1 : 1;
    }
    return 0;
}

/* str_ functions ---------------------------------------------------------- */
inline size_t ff_strlen(const char* s) { return strlen(s); }
inline char* ff_strcpy(char* d, const char* s) { return strcpy(d, s); }
inline int ff_strcmp(const char* a, const char* b) { return strcmp(a, b); }
inline char* ff_strncpy(char* d, const char* s, size_t n) { return strncpy(d, s, n); }
inline char* ff_strchr(const char* s, int c) {
    for (; *s; ++s) if (*s == static_cast<char>(c)) return const_cast<char*>(s);
    return c == 0 ? const_cast<char*>(s) : nullptr;
}
inline char* ff_strrchr(const char* s, int c) {
    const char* last = nullptr;
    for (; *s; ++s) if (*s == static_cast<char>(c)) last = s;
    return c == 0 ? const_cast<char*>(s) : const_cast<char*>(last);
}
inline int ff_isspace(int c) { return c == ' ' || (c >= '\t' && c <= '\r'); }
inline int ff_isupper(int c) { return c >= 'A' && c <= 'Z'; }
inline int ff_islower(int c) { return c >= 'a' && c <= 'z'; }
inline int ff_isdigit(int c) { return c >= '0' && c <= '9'; }
inline int ff_isalpha(int c) { return ff_isupper(c) || ff_islower(c); }
inline int ff_isalnum(int c) { return ff_isalpha(c) || ff_isdigit(c); }
inline int ff_tolower(int c) { return ff_isupper(c) ? c - 'A' + 'a' : c; }
inline int ff_toupper(int c) { return ff_islower(c) ? c - 'a' + 'A' : c; }
inline long ff_strtol(const char* s, char** end, int base) {
    long value = 0;
    while (ff_isdigit(*s)) { value = value * base + (*s - '0'); ++s; }
    if (end) *end = const_cast<char*>(s);
    return value;
}
inline int ff_strncmp(const char* a, const char* b, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        if (a[i] != b[i]) return static_cast<unsigned char>(a[i]) - static_cast<unsigned char>(b[i]);
        if (a[i] == '\0') return 0;
    }
    return 0;
}
inline int ff_atoi(const char* s) { return static_cast<int>(ff_strtol(s, nullptr, 10)); }

/* heap (ff_memalloc/ff_memfree) -------------------------------------------- */
inline void* ff_memalloc(size_t n) { return Memory::allocate(n); }
inline void ff_memfree(void* p) { Memory::deallocate(p); }

#endif /* FF_ZANOP_SYS_H */
