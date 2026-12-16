// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- FreeBSD network-driver compatibility layer (see
// LICENSES/exempt/BSD-drivers-exception.txt). Original to Zanop; may be
// redistributed under BSD-3-Clause instead of the kernel's AGPL-3.0.

#ifndef COMPAT_FREEBSD_SBUF_HPP
#define COMPAT_FREEBSD_SBUF_HPP

// <sys/sbuf.h>: a fixed-length string builder over a caller buffer, which is
// the only form the ported drivers use (virtio_describe). Output that does
// not fit is dropped and sbuf_overflowed() reports it.

#include "types.hpp"
#include "libkern.hpp"

#define SBUF_FIXEDLEN 0x00000000

struct sbuf {
    char*  s_buf;
    size_t s_size;       // capacity including the terminating NUL
    size_t s_len;
    int    s_flags;
    bool   s_overflow;
    bool   s_finished;
};

namespace freebsd {

inline struct sbuf* sbuf_new(struct sbuf* s, char* buf, int length, int flags) {
    if (s == nullptr || buf == nullptr || length <= 0) return nullptr;
    s->s_buf = buf; s->s_size = static_cast<size_t>(length); s->s_len = 0;
    s->s_flags = flags; s->s_overflow = false; s->s_finished = false;
    buf[0] = '\0';
    return s;
}
inline int sbuf_bcat(struct sbuf* s, const void* data, size_t len) {
    if (s->s_finished) return -1;
    const size_t room = s->s_size - 1 - s->s_len;
    const size_t n = len < room ? len : room;
    __builtin_memcpy(s->s_buf + s->s_len, data, n);
    s->s_len += n;
    s->s_buf[s->s_len] = '\0';
    if (n < len) { s->s_overflow = true; return -1; }
    return 0;
}
inline int sbuf_cat(struct sbuf* s, const char* str) { return sbuf_bcat(s, str, __builtin_strlen(str)); }
inline int sbuf_vprintf(struct sbuf* s, const char* fmt, __builtin_va_list ap) {
    char text[256];
    vsnprintf(text, sizeof(text), fmt, ap);
    return sbuf_cat(s, text);
}
inline int sbuf_printf(struct sbuf* s, const char* fmt, ...) {
    __builtin_va_list ap;
    __builtin_va_start(ap, fmt);
    const int r = sbuf_vprintf(s, fmt, ap);
    __builtin_va_end(ap);
    return r;
}
inline int sbuf_finish(struct sbuf* s) { s->s_finished = true; return s->s_overflow ? -1 : 0; }
inline int sbuf_overflowed(struct sbuf* s) { return s->s_overflow ? 1 : 0; }
inline char* sbuf_data(struct sbuf* s) { return s->s_buf; }
inline ssize_t sbuf_len(struct sbuf* s) { return s->s_overflow ? -1 : static_cast<ssize_t>(s->s_len); }
inline void sbuf_clear(struct sbuf* s) { s->s_len = 0; s->s_overflow = s->s_finished = false; s->s_buf[0] = '\0'; }
inline void sbuf_delete(struct sbuf* s) { s->s_buf = nullptr; }

} // namespace freebsd

using freebsd::sbuf_new;
using freebsd::sbuf_bcat;
using freebsd::sbuf_cat;
using freebsd::sbuf_vprintf;
using freebsd::sbuf_printf;
using freebsd::sbuf_finish;
using freebsd::sbuf_overflowed;
using freebsd::sbuf_data;
using freebsd::sbuf_len;
using freebsd::sbuf_clear;
using freebsd::sbuf_delete;

#endif
