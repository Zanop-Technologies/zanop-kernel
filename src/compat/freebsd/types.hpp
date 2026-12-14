// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- FreeBSD network-driver compatibility layer (see
// LICENSES/exempt/BSD-drivers-exception.txt). Original to Zanop; may be
// redistributed under BSD-3-Clause instead of the kernel's AGPL-3.0.

#ifndef COMPAT_FREEBSD_TYPES_HPP
#define COMPAT_FREEBSD_TYPES_HPP

// FreeBSD kernel source compatibility layer -- base scalar types.
//
// This header gives FreeBSD network-driver sources (if_em.c, if_igb.c,
// iflib consumers, ...) the scalar typedefs they expect, on top of the
// kernel's own src/types.hpp (which already provides the fixed-width
// uintN_t family and a freestanding memcpy/memset).
//
// Everything here is a *type* alias only. The runtime behaviour lives in
// compat.cpp; the higher-level kernel object models (bus, mbuf, ifnet) live
// in their own headers in this directory.

#include "../../types.hpp"

// Signed fixed-width types (src/types.hpp only provides the unsigned set).
typedef signed char        int8_t;
typedef signed short       int16_t;
typedef signed int         int32_t;
typedef signed long long   int64_t;

// FreeBSD's <sys/types.h> legacy spellings.
typedef char*    caddr_t;
typedef uint8_t  u_char;
typedef uint16_t u_short;
typedef uint32_t u_int;
typedef uint64_t u_long;
typedef uint8_t  u_int8_t;
typedef uint16_t u_int16_t;
typedef uint32_t u_int32_t;
typedef uint64_t u_int64_t;
typedef int64_t  intmax_t;
typedef uint64_t uintmax_t;
typedef long     ssize_t;
typedef long     off_t;
typedef long     time_t;
typedef int      boolean_t;
typedef uint64_t vm_offset_t;
typedef uint64_t vm_paddr_t;
typedef uint64_t vm_size_t;
typedef int      cpumask_t;

// Bus / DMA address widths used throughout the FreeBSD bus APIs.
typedef uint64_t bus_addr_t;
typedef uint64_t bus_size_t;
// bus_dma_tag_t and bus_dma_segment_t are declared in bus_dma.hpp
typedef uint64_t bus_space_tag_t;
typedef uint64_t bus_space_handle_t;

// Opaque handles the driver treats as pointers to its own objects.
// device_t is a pointer type, as in FreeBSD (drivers store it in `struct
// device *` fields), but it is never dereferenced: the pointer value encodes
// bus/slot/function with bit 24 set so it is never null. The real
// definitions of mbuf/ifnet live in mbuf.hpp/ifnet.hpp, included by the
// headers that need them.
struct device;
typedef struct device* device_t;

#ifndef __dead2
#define __dead2 __attribute__((noreturn))
#endif
#ifndef __unused
#define __unused __attribute__((unused))
#endif
#ifndef __packed
#define __packed __attribute__((packed))
#endif
#ifndef __aligned
#define __aligned(x) __attribute__((aligned(x)))
#endif
#ifndef __printflike
#define __printflike(fmtarg, firstvararg) \
    __attribute__((format(printf, fmtarg, firstvararg)))
#endif

#ifndef NULL
#define NULL nullptr
#endif

#endif
