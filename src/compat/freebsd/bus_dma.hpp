// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- FreeBSD network-driver compatibility layer (see
// LICENSES/exempt/BSD-drivers-exception.txt). Original to Zanop; may be
// redistributed under BSD-3-Clause instead of the kernel's AGPL-3.0.

#ifndef COMPAT_FREEBSD_BUS_DMA_HPP
#define COMPAT_FREEBSD_BUS_DMA_HPP

// <sys/bus_dma.h> for FreeBSD network drivers.
//
// FreeBSD drivers allocate descriptor rings and packet buffers through DMA
// tags, then hand the bus addresses to the NIC. Zanop identity-maps its
// kernel heap (virtual == physical for addresses below 1 GiB), so a bus
// address is simply the CPU pointer. The tag is a statically allocated
// descriptor carrying the alignment/limits the driver requested; map/unmap
// fill in the segments and sync is a no-op because cache coherency is
// guaranteed on x86 (and there is no IOMMU in the VM targets).

#include "types.hpp"

namespace freebsd {

struct bus_dmamap;
struct bus_dma_segment {
    bus_addr_t ds_addr;
    bus_size_t ds_len;
};

struct bus_dmamap {
    int  nsegments;
    struct bus_dma_segment segments[32];   // enough for a maximal jumbo ring
};

struct bus_dma_tag {
    bus_size_t      alignment;
    bus_size_t      boundary;
    bus_size_t      lowaddr;
    bus_size_t      highaddr;
    int             maxsize;
    int             nsegments;
    int             maxsegsize;
    int             flags;
    int             active;
};

typedef struct bus_dma_tag* bus_dma_tag_t;
typedef struct bus_dmamap* bus_dmamap_t;

// bus_dmamem_alloc() hands back both an address and a tag describing the
// buffer; the two allocator flags don't change the mapping here.
#define BUS_DMA_WAITOK      0x0000
#define BUS_DMA_NOWAIT      0x0001
#define BUS_DMA_ZERO        0x0002
#define BUS_DMA_COHERENT    0x0004
#define BUS_DMA_NOCACHE     0x0008
#define BUS_DMA_ALLOCNOW    0x0010

// Create/destroy a DMA tag. Returns 0 on success (FreeBSD convention).
int  bus_dma_tag_create(bus_dma_tag_t parent, bus_size_t alignment,
                        bus_size_t boundary, bus_addr_t lowaddr,
                        bus_addr_t highaddr, bus_dma_tag_t* dmat);
int  bus_dma_tag_destroy(bus_dma_tag_t dmat);

// Allocate a physically contiguous DMA buffer (kern heap, identity-mapped).
int  bus_dmamem_alloc(bus_dma_tag_t dmat, void** vaddr, int flags,
                      bus_dmamap_t* mapp);
void bus_dmamem_free(bus_dma_tag_t dmat, void* vaddr, bus_dmamap_t map);

// Create an empty map that load()/load_mbuf() populate.
int  bus_dmamap_create(bus_dma_tag_t dmat, int flags, bus_dmamap_t* mapp);
int  bus_dmamap_destroy(bus_dma_tag_t dmat, bus_dmamap_t map);
int  bus_dmamap_load(bus_dma_tag_t dmat, bus_dmamap_t map, void* buf,
                     bus_size_t buflen, void (*callback)(void*, bus_dma_segment_t*, int, int),
                     void* callback_arg, int flags);
void bus_dmamap_unload(bus_dma_tag_t dmat, bus_dmamap_t map);
// Sync is a no-op on cache-coherent x86; the call form is kept.
void bus_dmamap_sync(bus_dma_tag_t dmat, bus_dmamap_t map, int op);
void bus_dmamap_sync_int(bus_dma_tag_t dmat, bus_dmamap_t map, int op);

// These are the caller-side macros freebsd's busdma provides too.
#define BUS_DMASYNC_PREREAD   1
#define BUS_DMASYNC_POSTREAD  2
#define BUS_DMASYNC_PREWRITE  4
#define BUS_DMASYNC_POSTWRITE 8

// Drivers call `bus_dmamap_sync` on the map; keep the vector-passing
// bus_space ops out -- drivers read/write MMIO directly in Zanop.
struct bus_space_tag;
struct bus_space_handle;

} // namespace freebsd

using freebsd::bus_dma_tag_create;
using freebsd::bus_dma_tag_destroy;
using freebsd::bus_dmamem_alloc;
using freebsd::bus_dmamem_free;
using freebsd::bus_dmamap_create;
using freebsd::bus_dmamap_destroy;
using freebsd::bus_dmamap_load;
using freebsd::bus_dmamap_unload;
using freebsd::bus_dmamap_sync;
using freebsd::bus_dmamap_sync_int;

#endif
