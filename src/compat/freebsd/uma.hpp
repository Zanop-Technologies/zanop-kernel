// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// <vm/uma.h>: fixed-size object zones. A zone is a size and a live count over
// malloc(); there is no per-CPU caching, slab or reclaim.
#ifndef ZANOP_FREEBSD_UMA_HPP
#define ZANOP_FREEBSD_UMA_HPP

#include "malloc.hpp"

namespace freebsd {

struct uma_zone {
    size_t size;
    int    cur;      // live objects
};
typedef struct uma_zone* uma_zone_t;

#define UMA_ALIGN_PTR   (sizeof(void*) - 1)
#define UMA_ZONE_ZINIT  0

inline uma_zone_t uma_zcreate(const char*, size_t size, void*, void*, void*, void*,
                              int, uint32_t) {
    auto* z = static_cast<uma_zone_t>(malloc(sizeof(uma_zone), M_DEVBUF, M_NOWAIT | M_ZERO));
    if (z != nullptr) z->size = size;
    return z;
}
inline void* uma_zalloc(uma_zone_t z, int flags) {
    if (z == nullptr) return nullptr;
    void* p = malloc(z->size, M_DEVBUF, flags);
    if (p != nullptr) ++z->cur;
    return p;
}
inline void uma_zfree(uma_zone_t z, void* p) {
    if (z == nullptr || p == nullptr) return;
    free(p, M_DEVBUF);
    --z->cur;
}
inline int  uma_zone_get_cur(uma_zone_t z) { return z != nullptr ? z->cur : 0; }
inline void uma_zdestroy(uma_zone_t z) { free(z, M_DEVBUF); }

} // namespace freebsd

#endif
