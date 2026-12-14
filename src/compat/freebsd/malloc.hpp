// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- FreeBSD network-driver compatibility layer (see
// LICENSES/exempt/BSD-drivers-exception.txt). Original to Zanop; may be
// redistributed under BSD-3-Clause instead of the kernel's AGPL-3.0.

#ifndef COMPAT_FREEBSD_MALLOC_HPP
#define COMPAT_FREEBSD_MALLOC_HPP

// <sys/malloc.h> replacement backed by Zanop's kernel heap
// (Memory::allocate / Memory::deallocate).
//
// FreeBSD drivers allocate their softc, ring arrays, filter lists, etc. with
// malloc(M_ZERO ...). We keep the same signature -- (size, type, flags) -- and
// honour M_ZERO and M_NOWAIT; M_WAITOK is accepted but the heap never blocks.

#include "types.hpp"

namespace freebsd {

struct malloc_type { int mt_unused; };
typedef struct malloc_type* malloc_type_t;

// The type argument is a tag pointer; the kernel ignores it but keeps it in
// the signature so `malloc(sizeof(struct em_softc), M_EM, M_ZERO|M_WAITOK)`
// compiles unmodified.
void* malloc(size_t size, struct malloc_type* type, int flags);
void  free(void* ptr, struct malloc_type* type);

} // namespace freebsd

using freebsd::malloc;
using freebsd::free;

#define M_ZERO   0x0100
#define M_NOWAIT 0x0001
#define M_WAITOK 0x0002
#define M_NODUMP 0x0800

// MALLOC_DEFINE/MALLOC_DECLARE describe a malloc type. We only need a
// distinct, statically allocated symbol so the driver's M_XXX tag exists.
#define MALLOC_DECLARE(type) extern struct freebsd::malloc_type type[1]
#define MALLOC_DEFINE(type, shortdesc, longdesc) \
    struct freebsd::malloc_type type[1] = {{ 0 }}

MALLOC_DECLARE(M_DEVBUF);
MALLOC_DECLARE(M_TEMP);

#endif
