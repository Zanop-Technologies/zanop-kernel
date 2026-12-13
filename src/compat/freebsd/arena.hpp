// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- FreeBSD network-driver compatibility layer (see
// LICENSES/exempt/BSD-drivers-exception.txt). Original to Zanop; may be
// redistributed under BSD-3-Clause instead of the kernel's AGPL-3.0.

#ifndef COMPAT_FREEBSD_ARENA_HPP
#define COMPAT_FREEBSD_ARENA_HPP

// A DMA-safe allocation arena for the FreeBSD compat layer.
//
// Zanop's own kernel heap is 100 KiB and lives at a virtual address that is
// not its physical address (boot.asm maps 0x440000000.. onto physical
// 0x10000000..). Neither suits a real driver: an Intel NIC wants rings and
// receive clusters measured in megabytes, and it must be handed physical
// addresses. The compat layer therefore allocates from this arena: one
// static, page-aligned block in the kernel image's .bss, where
// physical = virtual - KERNEL_VMA (see dma_phys.hpp), and the memory is
// contiguous. A plain first-fit allocator with coalescing; no locking (the
// compat layer runs on one CPU, polled from the network loop).

#include "types.hpp"

namespace freebsd {

// Total arena size. 8 MiB holds a 1024-descriptor Intel RX ring with its
// clusters and leaves room for mbuf headers and TX state.
#ifndef ZANOP_ARENA_BYTES
#define ZANOP_ARENA_BYTES (8u * 1024u * 1024u)
#endif

void*  arena_alloc(size_t size, size_t alignment);   // nullptr when full; alignment: power of two
void   arena_free(void* ptr);                        // ignores nullptr and pointers not from the arena
size_t arena_free_bytes();                           // payload bytes still available (sum of free blocks)
bool   arena_owns(const void* ptr);

} // namespace freebsd

#endif
