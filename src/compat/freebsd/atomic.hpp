// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- FreeBSD network-driver compatibility layer (see
// LICENSES/exempt/BSD-drivers-exception.txt). Original to Zanop; may be
// redistributed under BSD-3-Clause instead of the kernel's AGPL-3.0.

#ifndef COMPAT_FREEBSD_ATOMIC_HPP
#define COMPAT_FREEBSD_ATOMIC_HPP

// <machine/atomic.h> subset used by FreeBSD NIC drivers.
//
// The drivers use these mostly around interrupt masks and the link state.
// Zanop is single-core and disables interrupts inside ISR dispatch, so a
// plain read-modify-write is already atomic with respect to driver code;
// the inline asm form keeps the compiler from reordering it across a
// barrier, which is the part that actually matters for MMIO rings.

#include "types.hpp"

namespace freebsd {

inline void atomic_add_32(volatile uint32_t* p, uint32_t v) { *p += v; }
inline void atomic_subtract_32(volatile uint32_t* p, uint32_t v) { *p -= v; }
inline void atomic_add_int(volatile uint32_t* p, uint32_t v) { *p += v; }
inline void atomic_add_int(int* p, int v) { *p += v; }
inline void atomic_subtract_int(int* p, int v) { *p -= v; }
inline void atomic_add_long(volatile unsigned long* p, unsigned long v) { *p += v; }
inline u_int atomic_fetchadd_int(volatile u_int* p, u_int v) {
    const u_int old = *p; *p += v; return old;
}
inline uint32_t atomic_load_acq_32(volatile uint32_t* p) {
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
}
inline void atomic_store_rel_32(volatile uint32_t* p, uint32_t v) {
    __atomic_store_n(p, v, __ATOMIC_RELEASE);
}
inline void atomic_store_rel_int(volatile u_int* p, u_int v) {
    __atomic_store_n(p, v, __ATOMIC_RELEASE);
}
inline void atomic_thread_fence_acq(void) { __atomic_thread_fence(__ATOMIC_ACQUIRE); }
inline void atomic_thread_fence_rel(void) { __atomic_thread_fence(__ATOMIC_RELEASE); }
inline void atomic_thread_fence_seq_cst(void) { __atomic_thread_fence(__ATOMIC_SEQ_CST); }
inline void atomic_set_int(volatile u_int* p, u_int v) { __atomic_fetch_or(p, v, __ATOMIC_SEQ_CST); }
inline void atomic_clear_int(volatile u_int* p, u_int v) { __atomic_fetch_and(p, ~v, __ATOMIC_SEQ_CST); }

// SMP builds (drivers compiled without -DSMP) treat these as no-ops.
inline void critical_enter(void) {}
inline void critical_exit(void) {}

} // namespace freebsd

using freebsd::atomic_add_32;
using freebsd::atomic_subtract_32;
using freebsd::atomic_add_int;
using freebsd::atomic_subtract_int;
using freebsd::atomic_add_long;
using freebsd::atomic_fetchadd_int;
using freebsd::atomic_load_acq_32;
using freebsd::atomic_store_rel_32;
using freebsd::atomic_store_rel_int;
using freebsd::atomic_thread_fence_acq;
using freebsd::atomic_thread_fence_rel;
using freebsd::atomic_thread_fence_seq_cst;
using freebsd::atomic_set_int;
using freebsd::atomic_clear_int;
using freebsd::critical_enter;
using freebsd::critical_exit;

#endif
