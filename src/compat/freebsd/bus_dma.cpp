// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- FreeBSD network-driver compatibility layer (see
// LICENSES/exempt/BSD-drivers-exception.txt). Original to Zanop; may be
// redistributed under BSD-3-Clause instead of the kernel's AGPL-3.0.

#include "bus_dma.hpp"
#include "arena.hpp"
#include "dma_phys.hpp"

namespace freebsd {

namespace {

template <typename T>
T* new_zeroed() {
    T* object = static_cast<T*>(arena_alloc(sizeof(T), 16));
    if (object != nullptr) memset(object, 0, sizeof(T));
    return object;
}

// Appends [phys, phys + length) to `out`, cut at the tag's maximum segment
// size and boundary. Returns false when the tag's segment count would be
// exceeded.
bool add_range(const bus_dma_tag* tag, bus_dma_segment_t* out, int* count,
               bus_addr_t phys, bus_size_t length) {
    while (length > 0) {
        bus_size_t piece = length;
        if (tag->maxsegsz != 0 && piece > tag->maxsegsz) piece = tag->maxsegsz;
        if (tag->boundary != 0) {
            const bus_size_t to_boundary = tag->boundary - (phys & (tag->boundary - 1));
            if (piece > to_boundary) piece = to_boundary;
        }
        if (*count >= tag->nsegments || *count >= BUS_DMA_MAX_SEGMENTS) return false;
        out[*count].ds_addr = phys;
        out[*count].ds_len = piece;
        ++*count;
        phys += piece;
        length -= piece;
    }
    return true;
}

// No bounce buffers: memory the card cannot reach is an error, not a copy.
bool reachable(const bus_dma_tag* tag, bus_addr_t phys, bus_size_t length) {
    if (tag->lowaddr == BUS_SPACE_MAXADDR) return true;
    return length == 0 || phys + length - 1 <= tag->lowaddr;
}

} // namespace

void busdma_lock_mutex(void*, int) {}
void dflt_lock(void*, int) {}

int bus_dma_tag_create(bus_dma_tag_t parent, bus_size_t alignment, bus_size_t boundary,
                       bus_addr_t lowaddr, bus_addr_t highaddr,
                       bus_dma_filter_t*, void*,
                       bus_size_t maxsize, int nsegments, bus_size_t maxsegsz,
                       int flags, bus_dma_lock_t*, void*, bus_dma_tag_t* dmat) {
    if (dmat == nullptr) return EINVAL;
    if (alignment != 0 && (alignment & (alignment - 1)) != 0) return EINVAL;
    if (boundary != 0 && (boundary & (boundary - 1)) != 0) return EINVAL;
    bus_dma_tag* tag = new_zeroed<bus_dma_tag>();
    if (tag == nullptr) return ENOMEM;
    tag->parent = parent;
    tag->alignment = alignment ? alignment : 1;
    tag->boundary = boundary;
    tag->lowaddr = lowaddr;
    tag->highaddr = highaddr;
    tag->maxsize = maxsize;
    tag->nsegments = nsegments > BUS_DMA_MAX_SEGMENTS ? BUS_DMA_MAX_SEGMENTS : nsegments;
    tag->maxsegsz = maxsegsz;
    tag->flags = flags;
    if (parent != nullptr) {                     // a child inherits the tighter limits
        if (parent->lowaddr < tag->lowaddr) tag->lowaddr = parent->lowaddr;
        if (parent->alignment > tag->alignment) tag->alignment = parent->alignment;
    }
    *dmat = tag;
    return 0;
}

int bus_dma_tag_destroy(bus_dma_tag_t dmat) {
    arena_free(dmat);
    return 0;
}

int bus_dmamem_alloc(bus_dma_tag_t dmat, void** vaddr, int flags, bus_dmamap_t* mapp) {
    if (dmat == nullptr || vaddr == nullptr) return EINVAL;
    size_t alignment = dmat->alignment < 16 ? 16 : static_cast<size_t>(dmat->alignment);
    void* memory = arena_alloc(static_cast<size_t>(dmat->maxsize), alignment);
    if (memory == nullptr) return ENOMEM;
    if (!reachable(dmat, dma_phys(memory), dmat->maxsize)) {
        arena_free(memory);
        return ENOMEM;
    }
    if (flags & BUS_DMA_ZERO) memset(memory, 0, static_cast<size_t>(dmat->maxsize));
    bus_dmamap* map = new_zeroed<bus_dmamap>();
    if (map == nullptr) {
        arena_free(memory);
        return ENOMEM;
    }
    map->kind = 1;
    *vaddr = memory;
    if (mapp != nullptr) *mapp = map; else arena_free(map);
    return 0;
}

void bus_dmamem_free(bus_dma_tag_t, void* vaddr, bus_dmamap_t map) {
    arena_free(map);
    arena_free(vaddr);
}

int bus_dmamap_create(bus_dma_tag_t, int, bus_dmamap_t* mapp) {
    if (mapp == nullptr) return EINVAL;
    bus_dmamap* map = new_zeroed<bus_dmamap>();
    if (map == nullptr) return ENOMEM;
    *mapp = map;
    return 0;
}

int bus_dmamap_destroy(bus_dma_tag_t, bus_dmamap_t map) {
    arena_free(map);
    return 0;
}

int bus_dmamap_load(bus_dma_tag_t dmat, bus_dmamap_t map, void* buf, bus_size_t buflen,
                    bus_dmamap_callback_t* callback, void* callback_arg, int) {
    if (dmat == nullptr || map == nullptr || buf == nullptr) return EINVAL;
    int count = 0;
    int error = 0;
    if (buflen > dmat->maxsize && dmat->maxsize != 0) error = EINVAL;
    else if (!reachable(dmat, dma_phys(buf), buflen)) error = EINVAL;
    else if (!add_range(dmat, map->segments, &count, dma_phys(buf), buflen)) error = EFBIG;
    map->nsegments = error ? 0 : count;
    if (callback != nullptr) callback(callback_arg, map->segments, map->nsegments, error);
    return error;
}

int bus_dmamap_load_mbuf_sg(bus_dma_tag_t dmat, bus_dmamap_t map, struct mbuf* m,
                            bus_dma_segment_t* segs, int* nsegs, int) {
    if (dmat == nullptr || map == nullptr || m == nullptr || segs == nullptr || nsegs == nullptr)
        return EINVAL;
    int count = 0;
    for (const struct mbuf* piece = m; piece != nullptr; piece = piece->m_next) {
        if (piece->m_len <= 0) continue;
        const bus_addr_t phys = dma_phys(piece->m_data);
        const bus_size_t length = static_cast<bus_size_t>(piece->m_len);
        if (!reachable(dmat, phys, length)) { *nsegs = 0; return EINVAL; }
        if (!add_range(dmat, segs, &count, phys, length)) { *nsegs = 0; return EFBIG; }
    }
    *nsegs = count;
    map->nsegments = count;
    return 0;
}

void bus_dmamap_unload(bus_dma_tag_t, bus_dmamap_t map) {
    if (map != nullptr) map->nsegments = 0;
}

void bus_dmamap_sync(bus_dma_tag_t, bus_dmamap_t, int) {
    __sync_synchronize();     // x86 DMA is coherent; only the ordering matters
}

} // namespace freebsd
