// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- forced into the build of the unmodified virtqueue.c (like
// e1000_cxx.h for e1000_82542.c).
//
// virtqueue.c is C. It declares `struct vq_desc_extra` inside `struct
// virtqueue`; in C that tag has file scope, in C++ it is scoped to virtqueue,
// so the functions' own `struct vq_desc_extra *dxp` would name a different,
// incomplete type. The Makefile therefore builds virtqueue.c from a copy in
// which only that nested definition is replaced by a use of this global one
// (the .c in the tree is untouched). Layout is identical to upstream's.
#ifndef ZANOP_VIRTQUEUE_CXX_H
#define ZANOP_VIRTQUEUE_CXX_H
#include "zanop_freebsd.h"
struct vring_desc;
struct vq_desc_extra {
	void		  *cookie;
	struct vring_desc *indirect;
	vm_paddr_t	   indirect_paddr;
	uint16_t	   ndescs;
};
#endif
