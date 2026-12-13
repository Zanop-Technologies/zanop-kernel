// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- FreeBSD network-driver compatibility layer (see
// LICENSES/exempt/BSD-drivers-exception.txt). Original to Zanop; may be
// redistributed under BSD-3-Clause instead of the kernel's AGPL-3.0.

// mbuf allocation and chain handling for the FreeBSD compatibility layer
// (see mbuf.hpp). Only malloc()/free() are needed from the rest of the
// layer, so this file is also built for the host tests (tests/net/test_mbuf.cpp).

#include "mbuf.hpp"
#include "malloc.hpp"


namespace freebsd {

namespace {

inline char* buffer_start(struct mbuf* m) {
    return (m->m_flags & M_EXT) ? static_cast<char*>(m->m_ext.ext_buf) : m->m_dat;
}

inline int buffer_size(const struct mbuf* m) {
    return (m->m_flags & M_EXT) ? static_cast<int>(m->m_ext.ext_size) : MLEN;
}

struct mbuf* alloc_header(int how, int type, int flags) {
    struct mbuf* m = static_cast<struct mbuf*>(malloc(sizeof(struct mbuf), nullptr, how | M_ZERO));
    if (m == nullptr) return nullptr;
    m->m_type = static_cast<short>(type);
    m->m_data = m->m_dat;
    if (flags & M_PKTHDR) m->m_flags |= M_PKTHDR;
    return m;
}

} // namespace

struct mbuf* m_get(int how, int type) {
    return alloc_header(how, type, 0);
}

struct mbuf* m_gethdr(int how, int type) {
    return alloc_header(how, type, M_PKTHDR);
}

struct mbuf* m_getjcl(int how, int type, int flags, int size) {
    struct mbuf* m = alloc_header(how, type, flags);
    if (m == nullptr) return nullptr;
    if (size <= MLEN) return m;                       // fits in the mbuf itself
    void* buffer = malloc(static_cast<size_t>(size), nullptr, how | (flags & M_ZERO));
    if (buffer == nullptr) {
        free(m, nullptr);
        return nullptr;
    }
    m->m_flags |= M_EXT;
    m->m_ext.ext_buf = buffer;
    m->m_ext.ext_size = static_cast<uint32_t>(size);
    m->m_data = static_cast<char*>(buffer);
    return m;
}

struct mbuf* m_free(struct mbuf* m) {
    if (m == nullptr) return nullptr;
    struct mbuf* next = m->m_next;
    if (m->m_flags & M_EXT) free(m->m_ext.ext_buf, nullptr);
    free(m, nullptr);
    return next;
}

void m_freem(struct mbuf* m) {
    while (m != nullptr) m = m_free(m);
}

int m_length(const struct mbuf* m) {
    int total = 0;
    for (; m != nullptr; m = m->m_next) total += m->m_len;
    return total;
}

void m_adj(struct mbuf* m, int len) {
    if (m == nullptr || len == 0) return;
    struct mbuf* head = m;
    if (len > 0) {
        int remaining = len;
        for (; m != nullptr && remaining > 0; m = m->m_next) {
            if (m->m_len <= remaining) {
                remaining -= m->m_len;
                m->m_len = 0;
            } else {
                m->m_len -= remaining;
                m->m_data += remaining;
                remaining = 0;
            }
        }
        if (head->m_flags & M_PKTHDR) head->m_pkthdr.len -= (len - remaining);
        return;
    }
    // Trim from the tail.
    len = -len;
    const int total = m_length(head);
    const int keep = len >= total ? 0 : total - len;
    int left = keep;
    for (m = head; m != nullptr; m = m->m_next) {
        if (m->m_len >= left) {
            m->m_len = left;
            left = 0;
            // everything after this mbuf is emptied
            for (struct mbuf* rest = m->m_next; rest != nullptr; rest = rest->m_next) rest->m_len = 0;
            break;
        }
        left -= m->m_len;
    }
    if (head->m_flags & M_PKTHDR) head->m_pkthdr.len = keep;
}

void m_move_pkthdr(struct mbuf* to, struct mbuf* from) {
    to->m_flags = (to->m_flags & (M_EXT | M_RDONLY)) | (from->m_flags & ~(M_EXT | M_RDONLY)) | M_PKTHDR;
    to->m_pkthdr = from->m_pkthdr;
    from->m_flags &= ~M_PKTHDR;
    from->m_pkthdr = pkthdr{};
}

void m_copydata(const struct mbuf* m, int off, int len, void* buf) {
    char* out = static_cast<char*>(buf);
    while (m != nullptr && off >= m->m_len) { off -= m->m_len; m = m->m_next; }
    while (m != nullptr && len > 0) {
        int count = m->m_len - off;
        if (count > len) count = len;
        memcpy(out, m->m_data + off, static_cast<size_t>(count));
        out += count;
        len -= count;
        off = 0;
        m = m->m_next;
    }
}

int m_append(struct mbuf* m, int len, const void* data) {
    if (m == nullptr || len < 0) return 0;
    struct mbuf* last = m;
    while (last->m_next != nullptr) last = last->m_next;
    if (M_TRAILINGSPACE(last) < len) return 0;     // no chain growth in this layer
    memcpy(last->m_data + last->m_len, data, static_cast<size_t>(len));
    last->m_len += len;
    if (m->m_flags & M_PKTHDR) m->m_pkthdr.len += len;
    return 1;
}

struct mbuf* m_pullup(struct mbuf* m, int len) {
    if (m == nullptr) return nullptr;
    if (len < 0 || len > MCLBYTES) { m_freem(m); return nullptr; }
    // Already contiguous?
    if (m->m_len >= len) return m;
    if (m_length(m) < len) { m_freem(m); return nullptr; }

    struct mbuf* flat = len <= MLEN ? m_get(M_NOWAIT, m->m_type)
                                    : m_getjcl(M_NOWAIT, m->m_type, 0, MCLBYTES);
    if (flat == nullptr) { m_freem(m); return nullptr; }
    if (m->m_flags & M_PKTHDR) m_move_pkthdr(flat, m);

    // Take `len` bytes from the front of the chain into `flat`.
    int need = len;
    while (m != nullptr && need > 0) {
        int count = m->m_len < need ? m->m_len : need;
        memcpy(flat->m_data + flat->m_len, m->m_data, static_cast<size_t>(count));
        flat->m_len += count;
        m->m_data += count;
        m->m_len -= count;
        need -= count;
        if (m->m_len == 0) m = m_free(m);
    }
    flat->m_next = m;
    return flat;
}

struct mbuf* m_dup(const struct mbuf* m, int how) {
    if (m == nullptr) return nullptr;
    const int total = m_length(m);
    struct mbuf* copy = m_getjcl(how, m->m_type, (m->m_flags & M_PKTHDR) ? M_PKTHDR : 0,
                                 total > MHLEN ? total : MHLEN);
    if (copy == nullptr) return nullptr;
    m_copydata(m, 0, total, copy->m_data);
    copy->m_len = total;
    if (m->m_flags & M_PKTHDR) {
        copy->m_pkthdr = m->m_pkthdr;
        copy->m_flags |= m->m_flags & ~(M_EXT | M_RDONLY);
        copy->m_pkthdr.len = total;
    }
    return copy;
}

// Squeezes a chain into at most `maxfrags` mbufs. This layer builds one flat
// buffer; that satisfies any maxfrags >= 1, and on failure the original chain
// is left alone, as upstream does.
struct mbuf* m_collapse(struct mbuf* m, int how, int maxfrags) {
    if (m == nullptr) return nullptr;
    int fragments = 0;
    for (const struct mbuf* f = m; f != nullptr; f = f->m_next) ++fragments;
    if (fragments <= maxfrags) return m;
    struct mbuf* flat = m_dup(m, how);
    if (flat == nullptr) return nullptr;
    m_freem(m);
    return flat;
}

} // namespace freebsd
