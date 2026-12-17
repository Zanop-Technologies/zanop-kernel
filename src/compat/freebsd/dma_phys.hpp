// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- FreeBSD network-driver compatibility layer (see
// LICENSES/exempt/BSD-drivers-exception.txt). Original to Zanop; may be
// redistributed under BSD-3-Clause instead of the kernel's AGPL-3.0.

#ifndef COMPAT_FREEBSD_DMA_PHYS_HPP
#define COMPAT_FREEBSD_DMA_PHYS_HPP

// Virtual -> physical (bus) address for DMA.
//
// What the card needs is the physical address. The kernel has three kinds of
// addresses (see src/arch/x86_64/boot.asm):
//   - the kernel image (.bss, .data, the DMA arena) is linked in the higher
//     half: physical = virtual - KERNEL_VMA;
//   - the heap window 0x440000000.. is mapped onto physical 0x10000000..
//     (page_table_l2_17: 128 blocks of 2 MiB);
//   - everything below 4 GiB is identity-mapped.

#include "types.hpp"

namespace freebsd {

constexpr uint64_t DMA_KERNEL_VMA        = 0xFFFFFFFF80000000ull;
constexpr uint64_t DMA_HEAP_WINDOW_VIRT  = 0x440000000ull;
constexpr uint64_t DMA_HEAP_WINDOW_PHYS  = 0x10000000ull;
constexpr uint64_t DMA_HEAP_WINDOW_BYTES = 128ull * 0x200000ull;

inline uint64_t dma_phys(const void* pointer) {
    const uint64_t v = reinterpret_cast<uintptr_t>(pointer);
    if (v >= DMA_KERNEL_VMA) return v - DMA_KERNEL_VMA;
    if (v >= DMA_HEAP_WINDOW_VIRT && v < DMA_HEAP_WINDOW_VIRT + DMA_HEAP_WINDOW_BYTES)
        return v - DMA_HEAP_WINDOW_VIRT + DMA_HEAP_WINDOW_PHYS;
    return v;
}

} // namespace freebsd

// vtophys(): the physical address of a kernel virtual address.
#define vtophys(p) freebsd::dma_phys(reinterpret_cast<const void*>(p))

#endif
