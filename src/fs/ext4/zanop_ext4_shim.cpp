// SPDX-License-Identifier: AGPL-3.0-or-later
// Zanop OS -- runtime for the lwext4 freestanding shim
// (src/fs/ext4/zanop_ext4_shim.h). Original to Zanop.

#include "zanop_ext4_shim.h"

extern "C" {

void* zanop_shim_memset(void* dst, int c, size_t n) {
    uint8_t* d = static_cast<uint8_t*>(dst);
    while (n--) *d++ = static_cast<uint8_t>(c);
    return dst;
}

void* zanop_shim_memcpy(void* dst, const void* src, size_t n) {
    uint8_t* d = static_cast<uint8_t*>(dst);
    const uint8_t* s = static_cast<const uint8_t*>(src);
    while (n--) *d++ = *s++;
    return dst;
}

void* zanop_shim_memmove(void* dst, const void* src, size_t n) {
    uint8_t* d = static_cast<uint8_t*>(dst);
    const uint8_t* s = static_cast<const uint8_t*>(src);
    if (d < s) { while (n--) *d++ = *s++; }
    else { d += n; s += n; while (n--) *--d = *--s; }
    return dst;
}

size_t zanop_shim_strlen(const char* s) {
    size_t n = 0;
    while (*s++) ++n;
    return n;
}

int zanop_shim_memcmp(const void* a, const void* b, size_t n) {
    const uint8_t* x = static_cast<const uint8_t*>(a);
    const uint8_t* y = static_cast<const uint8_t*>(b);
    while (n--) {
        if (*x != *y) return *x - *y;
        ++x; ++y;
    }
    return 0;
}

char* zanop_shim_strncpy(char* dst, const char* src, size_t n) {
    char* d = dst;
    while (n && *src) { *d++ = *src++; --n; }
    while (n--) *d++ = '\0';
    return dst;
}

int zanop_shim_strncmp(const char* a, const char* b, size_t n) {
    while (n && *a && *a == *b) { --n; ++a; ++b; }
    if (n == 0) return 0;
    return static_cast<unsigned char>(*a) - static_cast<unsigned char>(*b);
}

} // extern "C"
