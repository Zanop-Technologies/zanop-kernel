// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- FreeBSD network-driver compatibility layer (see
// LICENSES/exempt/BSD-drivers-exception.txt). Original to Zanop; may be
// redistributed under BSD-3-Clause instead of the kernel's AGPL-3.0.

#ifndef COMPAT_FREEBSD_BUS_DMA_HPP
#define COMPAT_FREEBSD_BUS_DMA_HPP

// <machine/bus.h> busdma for FreeBSD network drivers.
//
// Same calls and argument lists as FreeBSD's bus_dma(9), so an upstream
// driver compiles unmodified:
//   tag      -> the limits a driver asks for (alignment, boundary, address
//               range, maximum size, segment count, segment size);
//   dmamem   -> an aligned, zeroable block from the DMA arena (arena.hpp);
//   map/load -> turns kernel virtual addresses into the PHYSICAL segments the
//               card is given (dma_phys.hpp), split to the tag's limits.
// There is no IOMMU and no bounce buffering: a load that would need either
// (a buffer above the tag's lowaddr) fails with EINVAL. x86 DMA is cache
// coherent, so bus_dmamap_sync only orders memory (a full fence).

#include "types.hpp"
#include "forward.hpp"
#include "errno.hpp"
#include "mbuf.hpp"

namespace freebsd {

struct bus_dma_segment {
    bus_addr_t ds_addr;     // physical address
    bus_size_t ds_len;
};
typedef struct bus_dma_segment bus_dma_segment_t;

constexpr int BUS_DMA_MAX_SEGMENTS = 64;

struct bus_dmamap {
    int nsegments;
    int kind;                                   // 0 = plain map, 1 = from bus_dmamem_alloc
    struct bus_dma_segment segments[BUS_DMA_MAX_SEGMENTS];
};

struct bus_dma_tag {
    struct bus_dma_tag* parent;
    bus_size_t alignment;
    bus_size_t boundary;
    bus_addr_t lowaddr;
    bus_addr_t highaddr;
    bus_size_t maxsize;
    int        nsegments;
    bus_size_t maxsegsz;
    int        flags;
};

typedef struct bus_dma_tag* bus_dma_tag_t;
typedef struct bus_dmamap* bus_dmamap_t;

typedef void bus_dmamap_callback_t(void* arg, bus_dma_segment_t* segs, int nseg, int error);
typedef int  bus_dma_filter_t(void* arg, bus_addr_t paddr);
typedef void bus_dma_lock_t(void* arg, int op);

#define BUS_DMA_WAITOK      0x00
#define BUS_DMA_NOWAIT      0x01
#define BUS_DMA_ALLOCNOW    0x02
#define BUS_DMA_COHERENT    0x04
#define BUS_DMA_ZERO        0x08
#define BUS_DMA_NOCACHE     0x10
#define BUS_DMA_NOWRITE     0x20
#define BUS_DMA_NOCACHE_COMPAT 0x10

#define BUS_DMASYNC_PREREAD   1
#define BUS_DMASYNC_POSTREAD  2
#define BUS_DMASYNC_PREWRITE  4
#define BUS_DMASYNC_POSTWRITE 8

#define BUS_SPACE_MAXADDR_24BIT 0xFFFFFFull
#define BUS_SPACE_MAXADDR_32BIT 0xFFFFFFFFull
#define BUS_SPACE_MAXADDR       0xFFFFFFFFFFFFFFFFull
#define BUS_SPACE_MAXSIZE_24BIT 0xFFFFFFull
#define BUS_SPACE_MAXSIZE_32BIT 0xFFFFFFFFull
#define BUS_SPACE_MAXSIZE       0xFFFFFFFFFFFFFFFFull
#define BUS_SPACE_UNRESTRICTED  (~0ull)

#define BUS_DMA_LOCK   0x01
#define BUS_DMA_UNLOCK 0x02
void busdma_lock_mutex(void* arg, int op);          // does nothing: one CPU
void dflt_lock(void* arg, int op);

int  bus_dma_tag_create(bus_dma_tag_t parent, bus_size_t alignment, bus_size_t boundary,
                        bus_addr_t lowaddr, bus_addr_t highaddr,
                        bus_dma_filter_t* filtfunc, void* filtfuncarg,
                        bus_size_t maxsize, int nsegments, bus_size_t maxsegsz,
                        int flags, bus_dma_lock_t* lockfunc, void* lockfuncarg,
                        bus_dma_tag_t* dmat);
int  bus_dma_tag_destroy(bus_dma_tag_t dmat);

int  bus_dmamem_alloc(bus_dma_tag_t dmat, void** vaddr, int flags, bus_dmamap_t* mapp);
void bus_dmamem_free(bus_dma_tag_t dmat, void* vaddr, bus_dmamap_t map);

int  bus_dmamap_create(bus_dma_tag_t dmat, int flags, bus_dmamap_t* mapp);
int  bus_dmamap_destroy(bus_dma_tag_t dmat, bus_dmamap_t map);
int  bus_dmamap_load(bus_dma_tag_t dmat, bus_dmamap_t map, void* buf, bus_size_t buflen,
                     bus_dmamap_callback_t* callback, void* callback_arg, int flags);
// Maps a whole mbuf chain into `segs` (room for tag->nsegments); EFBIG when the
// chain needs more segments than the tag allows.
int  bus_dmamap_load_mbuf_sg(bus_dma_tag_t dmat, bus_dmamap_t map, struct mbuf* m,
                             bus_dma_segment_t* segs, int* nsegs, int flags);
void bus_dmamap_unload(bus_dma_tag_t dmat, bus_dmamap_t map);
void bus_dmamap_sync(bus_dma_tag_t dmat, bus_dmamap_t map, int op);

inline bus_dma_tag_t bus_get_dma_tag(device_t) { return nullptr; }

} // namespace freebsd

using freebsd::bus_dma_segment_t;
using freebsd::bus_dma_tag_t;
using freebsd::bus_dmamap_t;
using freebsd::bus_dmamap_callback_t;
using freebsd::bus_dma_filter_t;
using freebsd::bus_dma_lock_t;
using freebsd::busdma_lock_mutex;
using freebsd::dflt_lock;
using freebsd::bus_dma_tag_create;
using freebsd::bus_dma_tag_destroy;
using freebsd::bus_dmamem_alloc;
using freebsd::bus_dmamem_free;
using freebsd::bus_dmamap_create;
using freebsd::bus_dmamap_destroy;
using freebsd::bus_dmamap_load;
using freebsd::bus_dmamap_load_mbuf_sg;
using freebsd::bus_dmamap_unload;
using freebsd::bus_dmamap_sync;
using freebsd::bus_get_dma_tag;

#endif
