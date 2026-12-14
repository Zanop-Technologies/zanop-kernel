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
#define mb()  __asm__ __volatile__("mfence" ::: "memory")
#define rmb() __asm__ __volatile__("lfence" ::: "memory")
#define wmb() __asm__ __volatile__("sfence" ::: "memory")

// One CPU.
#define MAXCPU 1
#define CPU_FIRST() 0
#define CPU_NEXT(i) MAXCPU
extern int mp_ncpus;
extern int mp_maxid;
#define curcpu 0

namespace freebsd {

extern int bootverbose;

inline void bzero(void* p, size_t n)  { __builtin_memset(p, 0, n); }
inline void bcopy(const void* src, void* dst, size_t n) { __builtin_memmove(dst, src, n); }
inline int  bcmp(const void* a, const void* b, size_t n) { return __builtin_memcmp(a, b, n); }

int vsnprintf(char* buf, size_t size, const char* fmt, __builtin_va_list ap);
int snprintf(char* buf, size_t size, const char* fmt, ...)
    __attribute__((format(printf, 3, 4)));
int sprintf(char* buf, const char* fmt, ...)
    __attribute__((format(printf, 2, 3)));

} // namespace freebsd

using freebsd::bootverbose;
using freebsd::bzero;
using freebsd::bcopy;
using freebsd::bcmp;
using freebsd::vsnprintf;
using freebsd::snprintf;
using freebsd::sprintf;

#endif
