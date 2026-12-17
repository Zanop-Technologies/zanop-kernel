// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- FreeBSD network-driver compatibility layer (see
// LICENSES/exempt/BSD-drivers-exception.txt). Original to Zanop; may be
// redistributed under BSD-3-Clause instead of the kernel's AGPL-3.0.

#ifndef COMPAT_FREEBSD_LIBKERN_HPP
#define COMPAT_FREEBSD_LIBKERN_HPP

// <sys/libkern.h>, <sys/param.h> and <machine/atomic.h> odds and ends that
// network drivers use: byte functions with FreeBSD's argument order, the
// bounded printf family, rounding macros, page size, memory barriers, and
// the single-CPU facts <sys/smp.h> exports.

#include "types.hpp"

#define PAGE_SHIFT 12
#define PAGE_SIZE  4096
#define PAGE_MASK  (PAGE_SIZE - 1)

#define roundup(x, y)    ((((x) + ((y) - 1)) / (y)) * (y))
#define roundup2(x, y)   (((x) + ((y) - 1)) & (~((y) - 1)))
#define rounddown(x, y)  (((x) / (y)) * (y))
#define rounddown2(x, y) ((x) & (~((y) - 1)))
// cpu_spinwait(): the x86 PAUSE hint inside a polling loop.
#define cpu_spinwait() __asm__ __volatile__("pause" ::: "memory")

#define round_page(x)    (((x) + PAGE_MASK) & ~static_cast<decltype(x)>(PAGE_MASK))
#define trunc_page(x)    ((x) & ~static_cast<decltype(x)>(PAGE_MASK))
#define howmany(x, y)    (((x) + ((y) - 1)) / (y))
#define nitems(x)        (sizeof((x)) / sizeof((x)[0]))
#define powerof2(x)      ((((x) - 1) & (x)) == 0)
#ifndef MIN
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#endif
#ifndef offsetof
#define offsetof(type, member) __builtin_offsetof(type, member)
#endif

// Barriers. x86-64 stores are ordered; these are compiler + hardware fences.
// Host builds of the tests on other architectures use the compiler builtin.
#if defined(__x86_64__) || defined(__i386__)
#define mb()  __asm__ __volatile__("mfence" ::: "memory")
#define rmb() __asm__ __volatile__("lfence" ::: "memory")
#define wmb() __asm__ __volatile__("sfence" ::: "memory")
#else
#define mb()  __atomic_thread_fence(__ATOMIC_SEQ_CST)
#define rmb() __atomic_thread_fence(__ATOMIC_ACQUIRE)
#define wmb() __atomic_thread_fence(__ATOMIC_RELEASE)
#endif

// One CPU.
#define MAXCPU 1
#define CPU_FIRST() 0
#define CPU_NEXT(i) MAXCPU
extern int mp_ncpus;
extern int mp_maxid;
#define curcpu 0

namespace freebsd {

extern int bootverbose;

#ifndef CHAR_BIT
#define CHAR_BIT 8
#endif
#ifndef INT_MAX
#define INT_MAX 0x7fffffff
#endif
#define CACHE_LINE_SIZE 64
inline int memcmp(const void* a, const void* b, size_t n) { return __builtin_memcmp(a, b, n); }
inline int ffs(int v) { return __builtin_ffs(v); }
// ppsratecheck(): rate limiting is not needed here, so every event is allowed.
inline int ppsratecheck(struct timeval*, int*, int) { return 1; }
// Assertions compile out, as in a FreeBSD kernel without INVARIANTS.
#ifndef CTASSERT
#define CTASSERT(x) static_assert(x, "CTASSERT")
#endif
#ifndef IF_Gbps
#define IF_Gbps(n) (static_cast<uint64_t>(n) * 1000000000ull)
#endif
#define MPASS(ex) ((void)0)
#define M_ASSERTPKTHDR(m) ((void)0)

inline void bzero(void* p, size_t n)  { __builtin_memset(p, 0, n); }
// strlcpy(): bounded copy that always terminates; returns the source length.
inline size_t strlcpy(char* dst, const char* src, size_t size) {
    const size_t n = __builtin_strlen(src);
    if (size != 0) {
        const size_t c = n < size - 1 ? n : size - 1;
        __builtin_memcpy(dst, src, c);
        dst[c] = '\0';
    }
    return n;
}
inline void bcopy(const void* src, void* dst, size_t n) { __builtin_memmove(dst, src, n); }
inline int  bcmp(const void* a, const void* b, size_t n) { return __builtin_memcmp(a, b, n); }

int vsnprintf(char* buf, size_t size, const char* fmt, __builtin_va_list ap);
int snprintf(char* buf, size_t size, const char* fmt, ...)
    __attribute__((format(printf, 3, 4)));
int sprintf(char* buf, const char* fmt, ...)
    __attribute__((format(printf, 2, 3)));

// min()/max() of <sys/libkern.h>, usable on any pair of integer types.
template <class A, class B> inline auto min(A a, B b) -> decltype(a < b ? a : b) { return a < b ? a : b; }
template <class A, class B> inline auto max(A a, B b) -> decltype(a > b ? a : b) { return a > b ? a : b; }

// <sys/random.h>: not cryptographic; used for RSS key seeding and the like.
inline uint32_t arc4random_zanop_step() {
    static uint32_t x = 0x2545F491u;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    return x;
}
// KASSERT: assertions are compiled out, as in a FreeBSD kernel without INVARIANTS.
#ifndef KASSERT
#define KASSERT(exp, msg) ((void)0)
#endif

inline void arc4rand(void* ptr, unsigned int len, int /*reseed*/) {
    auto* p = static_cast<uint8_t*>(ptr);
    for (unsigned int i = 0; i < len; ++i) p[i] = static_cast<uint8_t>(arc4random_zanop_step() >> 11);
}

} // namespace freebsd

#ifndef __predict_true
#define __predict_true(exp)   __builtin_expect(!!(exp), 1)
#define __predict_false(exp)  __builtin_expect(!!(exp), 0)
#endif

using freebsd::min;
using freebsd::max;
using freebsd::arc4rand;
using freebsd::bootverbose;
using freebsd::bzero;
using freebsd::strlcpy;
using freebsd::bcopy;
using freebsd::bcmp;
using freebsd::vsnprintf;
using freebsd::snprintf;
using freebsd::sprintf;

#endif
