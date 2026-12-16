// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- FreeBSD network-driver compatibility layer (see
// LICENSES/exempt/BSD-drivers-exception.txt). Original to Zanop; may be
// redistributed under BSD-3-Clause instead of the kernel's AGPL-3.0.

#ifndef COMPAT_FREEBSD_SGLIST_HPP
#define COMPAT_FREEBSD_SGLIST_HPP

// <sys/sglist.h>: a scatter/gather list of physical segments, as virtio and
// other DMA drivers build them. Only the calls the ported drivers use are
// provided (init/reset/hold, alloc/free, append, append_phys, append_mbuf,
// count, length); upstream's bio/uio/user/vm_page variants have no meaning
// without those subsystems.

#include "types.hpp"
#include "forward.hpp"

typedef uint64_t vm_paddr_t;

struct sglist_seg {
    vm_paddr_t ss_paddr;
    size_t     ss_len;
};

struct sglist {
    struct sglist_seg* sg_segs;
    int                sg_refs;
    unsigned short     sg_nseg;
    unsigned short     sg_maxseg;
};

namespace freebsd {

inline void sglist_init(struct sglist* sg, unsigned short maxsegs, struct sglist_seg* segs) {
    sg->sg_segs = segs;
    sg->sg_nseg = 0;
    sg->sg_maxseg = maxsegs;
    sg->sg_refs = 1;
}
inline void sglist_reset(struct sglist* sg) { sg->sg_nseg = 0; }
inline struct sglist* sglist_hold(struct sglist* sg) { ++sg->sg_refs; return sg; }

struct sglist* sglist_alloc(int nsegs, int mflags);
void  sglist_free(struct sglist* sg);                 // drops a reference; frees at zero
int   sglist_append(struct sglist* sg, void* buf, size_t len);              // kernel virtual
int   sglist_append_phys(struct sglist* sg, vm_paddr_t paddr, size_t len);
int   sglist_append_mbuf(struct sglist* sg, struct mbuf* m0);
int   sglist_count(void* buf, size_t len);            // segments a buffer needs
size_t sglist_length(struct sglist* sg);

} // namespace freebsd

using freebsd::sglist_init;
using freebsd::sglist_reset;
using freebsd::sglist_hold;
using freebsd::sglist_alloc;
using freebsd::sglist_free;
using freebsd::sglist_append;
using freebsd::sglist_append_phys;
using freebsd::sglist_append_mbuf;
using freebsd::sglist_count;
using freebsd::sglist_length;

#endif
