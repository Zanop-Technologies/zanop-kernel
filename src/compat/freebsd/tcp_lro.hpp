// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- FreeBSD network-driver compatibility layer (see
// LICENSES/exempt/BSD-drivers-exception.txt). Original to Zanop; may be
// redistributed under BSD-3-Clause instead of the kernel's AGPL-3.0.

#ifndef COMPAT_FREEBSD_TCP_LRO_HPP
#define COMPAT_FREEBSD_TCP_LRO_HPP

// <netinet/tcp_lro.h>: large receive offload. The Zanop stack does not
// coalesce segments, so LRO is accepted and never consumes a packet:
// tcp_lro_rx() reports "not handled" and the driver falls back to if_input().

#include "types.hpp"
#include "errno.hpp"
#include "forward.hpp"

struct lro_ctrl {
    struct ifnet* ifp;
    int           lro_mbuf_max;
    unsigned      lro_cnt;
    uint64_t      lro_queued;    // statistics read by the driver sysctls
    uint64_t      lro_flushed;
};

namespace freebsd {

inline int tcp_lro_init(struct lro_ctrl* lc) {
    lc->ifp = nullptr; lc->lro_mbuf_max = 0; lc->lro_cnt = 8; lc->lro_queued = lc->lro_flushed = 0;
    return 0;
}
inline int tcp_lro_init_args(struct lro_ctrl* lc, struct ifnet* ifp, unsigned cnt, unsigned) {
    lc->ifp = ifp; lc->lro_mbuf_max = 0; lc->lro_cnt = cnt; lc->lro_queued = lc->lro_flushed = 0;
    return 0;
}
inline void tcp_lro_free(struct lro_ctrl*) {}
inline int  tcp_lro_rx(struct lro_ctrl*, struct mbuf*, uint32_t) { return EINVAL; }
inline void tcp_lro_flush_all(struct lro_ctrl*) {}
inline void tcp_lro_flush(struct lro_ctrl*, void*) {}
inline void tcp_lro_queue_mbuf(struct lro_ctrl*, struct mbuf*) {}

} // namespace freebsd

using freebsd::tcp_lro_init;
using freebsd::tcp_lro_init_args;
using freebsd::tcp_lro_free;
using freebsd::tcp_lro_rx;
using freebsd::tcp_lro_flush_all;
using freebsd::tcp_lro_flush;
using freebsd::tcp_lro_queue_mbuf;

#endif
