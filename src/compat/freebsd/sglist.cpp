// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- FreeBSD network-driver compatibility layer (see
// LICENSES/exempt/BSD-drivers-exception.txt). Original to Zanop; may be
// redistributed under BSD-3-Clause instead of the kernel's AGPL-3.0.

#include "sglist.hpp"
#include "dma_phys.hpp"
#include "mbuf.hpp"
#include "malloc.hpp"
#include "errno.hpp"

namespace freebsd {

struct sglist* sglist_alloc(int nsegs, int mflags) {
    if (nsegs <= 0 || nsegs > 0xFFFF) return nullptr;
    const size_t bytes = sizeof(struct sglist) + sizeof(struct sglist_seg) * static_cast<size_t>(nsegs);
    auto* sg = static_cast<struct sglist*>(malloc(bytes, nullptr, mflags));
    if (sg == nullptr) return nullptr;
    sglist_init(sg, static_cast<unsigned short>(nsegs), reinterpret_cast<struct sglist_seg*>(sg + 1));
    return sg;
}

void sglist_free(struct sglist* sg) {
    if (sg == nullptr) return;
    if (--sg->sg_refs == 0) free(sg, nullptr);
}

// Adds a physical range; a range that starts where the last segment ends
// extends it instead of using a new segment.
int sglist_append_phys(struct sglist* sg, vm_paddr_t paddr, size_t len) {
    if (len == 0) return 0;
    if (sg->sg_nseg > 0) {
        struct sglist_seg* last = &sg->sg_segs[sg->sg_nseg - 1];
        if (last->ss_paddr + last->ss_len == paddr) { last->ss_len += len; return 0; }
    }
    if (sg->sg_nseg == sg->sg_maxseg) return EFBIG;
    sg->sg_segs[sg->sg_nseg].ss_paddr = paddr;
    sg->sg_segs[sg->sg_nseg].ss_len = len;
    ++sg->sg_nseg;
    return 0;
}

// A kernel-virtual buffer is split at page boundaries; physically adjacent
// pieces merge back together in sglist_append_phys. All-or-nothing: on EFBIG
// the list is left as it was.
int sglist_append(struct sglist* sg, void* buf, size_t len) {
    const unsigned short saved = sg->sg_nseg;
    const size_t saved_len = saved > 0 ? sg->sg_segs[saved - 1].ss_len : 0;
    uintptr_t va = reinterpret_cast<uintptr_t>(buf);
    while (len > 0) {
        size_t chunk = 4096 - (va & 4095);
        if (chunk > len) chunk = len;
        const int error = sglist_append_phys(sg, dma_phys(reinterpret_cast<void*>(va)), chunk);
        if (error != 0) {
            sg->sg_nseg = saved;
            if (saved > 0) sg->sg_segs[saved - 1].ss_len = saved_len;
            return error;
        }
        va += chunk;
        len -= chunk;
    }
    return 0;
}

int sglist_append_mbuf(struct sglist* sg, struct mbuf* m0) {
    const unsigned short saved = sg->sg_nseg;
    const size_t saved_len = saved > 0 ? sg->sg_segs[saved - 1].ss_len : 0;
    for (struct mbuf* m = m0; m != nullptr; m = m->m_next) {
        if (m->m_len <= 0) continue;
        const int error = sglist_append(sg, m->m_data, static_cast<size_t>(m->m_len));
        if (error != 0) {
            sg->sg_nseg = saved;
            if (saved > 0) sg->sg_segs[saved - 1].ss_len = saved_len;
            return error;
        }
    }
    return 0;
}

// Upper bound on the segments a buffer needs (a physically contiguous run
// still counts once per page, as sglist_append merges them afterwards).
int sglist_count(void* buf, size_t len) {
    if (len == 0) return 0;
    const uintptr_t va = reinterpret_cast<uintptr_t>(buf);
    return static_cast<int>(((va & 4095) + len + 4095) / 4096);
}

size_t sglist_length(struct sglist* sg) {
    size_t total = 0;
    for (unsigned short i = 0; i < sg->sg_nseg; ++i) total += sg->sg_segs[i].ss_len;
    return total;
}

} // namespace freebsd
