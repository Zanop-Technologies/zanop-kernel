// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- FreeBSD network-driver compatibility layer (see
// LICENSES/exempt/BSD-drivers-exception.txt). Original to Zanop; may be
// redistributed under BSD-3-Clause instead of the kernel's AGPL-3.0.

#ifndef COMPAT_FREEBSD_BUF_RING_HPP
#define COMPAT_FREEBSD_BUF_RING_HPP

// <sys/buf_ring.h>: the fixed-size pointer ring FreeBSD drivers use as a
// multiqueue transmit queue. With one CPU and run-to-completion handlers no
// atomics are needed, so this is a plain ring that keeps the API (including
// the single/multi consumer and producer spellings).

#include "types.hpp"
#include "malloc.hpp"
#include "errno.hpp"

struct buf_ring {
    unsigned int br_head;        // next slot to fill
    unsigned int br_tail;        // next slot to take
    unsigned int br_size;        // slots, a power of two
    void**       br_ring;
};

namespace freebsd {

inline struct buf_ring* buf_ring_alloc(int count, struct malloc_type* type, int flags, void* /*lock*/) {
    if (count <= 0 || (count & (count - 1)) != 0) return nullptr;   // power of two
    auto* br = static_cast<struct buf_ring*>(malloc(sizeof(struct buf_ring), type, flags));
    if (br == nullptr) return nullptr;
    br->br_ring = static_cast<void**>(malloc(sizeof(void*) * static_cast<size_t>(count), type, flags));
    if (br->br_ring == nullptr) { free(br, type); return nullptr; }
    br->br_head = br->br_tail = 0;
    br->br_size = static_cast<unsigned int>(count);
    for (int i = 0; i < count; ++i) br->br_ring[i] = nullptr;
    return br;
}

inline void buf_ring_free(struct buf_ring* br, struct malloc_type* type) {
    if (br == nullptr) return;
    free(br->br_ring, type);
    free(br, type);
}

inline int buf_ring_count(struct buf_ring* br) {
    return static_cast<int>(br->br_head - br->br_tail);
}
inline int buf_ring_empty(struct buf_ring* br) { return br->br_head == br->br_tail; }
inline int buf_ring_full(struct buf_ring* br)  { return buf_ring_count(br) >= static_cast<int>(br->br_size); }

inline int buf_ring_enqueue(struct buf_ring* br, void* buf) {
    if (buf_ring_full(br)) return ENOBUFS;
    br->br_ring[br->br_head & (br->br_size - 1)] = buf;
    ++br->br_head;
    return 0;
}

inline void* buf_ring_dequeue_sc(struct buf_ring* br) {
    if (buf_ring_empty(br)) return nullptr;
    void* buf = br->br_ring[br->br_tail & (br->br_size - 1)];
    ++br->br_tail;
    return buf;
}
inline void* buf_ring_dequeue_mc(struct buf_ring* br) { return buf_ring_dequeue_sc(br); }

inline void* buf_ring_peek(struct buf_ring* br) {
    return buf_ring_empty(br) ? nullptr : br->br_ring[br->br_tail & (br->br_size - 1)];
}

// Put back the last dequeued entry (drivers call this after a failed send).
inline void buf_ring_advance_sc(struct buf_ring* br) { if (!buf_ring_empty(br)) ++br->br_tail; }

} // namespace freebsd

using freebsd::buf_ring_alloc;
using freebsd::buf_ring_free;
using freebsd::buf_ring_count;
using freebsd::buf_ring_empty;
using freebsd::buf_ring_full;
using freebsd::buf_ring_enqueue;
using freebsd::buf_ring_dequeue_sc;
using freebsd::buf_ring_dequeue_mc;
using freebsd::buf_ring_peek;
using freebsd::buf_ring_advance_sc;

#endif
