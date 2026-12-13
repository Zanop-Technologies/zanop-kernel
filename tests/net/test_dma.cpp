// Host test for the compat layer's DMA side: the arena allocator, the
// virtual -> physical translation and busdma (tags, memory, maps, mbuf
// loads). Built with a 1 MiB arena (ZANOP_ARENA_BYTES) so exhaustion is easy
// to reach.

#include "arena.hpp"
#include "bus_dma.hpp"
#include "dma_phys.hpp"

extern "C" int printf(const char* format, ...);
using namespace freebsd;   // what the include shim does for a driver

static int checks = 0, failures = 0;
#define CHECK(condition) do { ++checks; if (!(condition)) { ++failures; \
	printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); } } while (0)

// The compat malloc() the kernel provides in compat.cpp: from the arena.
namespace freebsd {
void* malloc(size_t size, struct malloc_type*, int flags) {
	void* p = arena_alloc(size, 16);
	if (p && (flags & M_ZERO)) memset(p, 0, size);
	return p;
}
void free(void* p, struct malloc_type*) { arena_free(p); }
}

static bool aligned(const void* p, unsigned long a) { return ((unsigned long)p & (a - 1)) == 0; }

static int g_cb_calls, g_cb_nseg, g_cb_error;
static bus_dma_segment_t g_cb_segs[BUS_DMA_MAX_SEGMENTS];
static void capture(void*, bus_dma_segment_t* segs, int nseg, int error) {
	++g_cb_calls; g_cb_nseg = nseg; g_cb_error = error;
	for (int i = 0; i < nseg; ++i) g_cb_segs[i] = segs[i];
}

static bus_dma_tag_t make_tag(bus_size_t align, bus_size_t boundary, bus_addr_t low,
                              bus_size_t maxsize, int nseg, bus_size_t maxseg) {
	bus_dma_tag_t t = nullptr;
	int e = bus_dma_tag_create(nullptr, align, boundary, low, BUS_SPACE_MAXADDR, nullptr, nullptr,
	                           maxsize, nseg, maxseg, 0, nullptr, nullptr, &t);
	CHECK(e == 0 && t != nullptr);
	return t;
}

int main() {
	// -- arena ----------------------------------------------------------------
	const size_t start_free = arena_free_bytes();
	CHECK(start_free > 1000000 && start_free < ZANOP_ARENA_BYTES);
	{
		void* a = arena_alloc(100, 16);
		void* b = arena_alloc(5000, 4096);
		void* c = arena_alloc(1, 64);
		CHECK(a && b && c);
		CHECK(aligned(a, 16) && aligned(b, 4096) && aligned(c, 64));
		CHECK(arena_owns(a) && arena_owns(b) && !arena_owns(&start_free));
		// no overlap: write each, nothing else changes
		for (int i = 0; i < 100; ++i) ((char*)a)[i] = 1;
		for (int i = 0; i < 5000; ++i) ((char*)b)[i] = 2;
		bool intact = true;
		for (int i = 0; i < 100; ++i) if (((char*)a)[i] != 1) intact = false;
		CHECK(intact);
		CHECK(arena_alloc(100, 3) == nullptr);                    // not a power of two
		arena_free((void*)&start_free);                               // foreign pointer: ignored
		arena_free(nullptr);
		arena_free(b); arena_free(a); arena_free(c);
		CHECK(arena_free_bytes() == start_free);                  // everything coalesced back
	}
	{   // exhaustion and recovery
		void* big = arena_alloc(start_free, 16);
		CHECK(big != nullptr);
		CHECK(arena_alloc(16, 16) == nullptr);
		arena_free(big);
		CHECK(arena_free_bytes() == start_free);
		void* blocks[64];
		for (int i = 0; i < 64; ++i) blocks[i] = arena_alloc(1000 + i, 16);
		for (int i = 0; i < 64; i += 2) arena_free(blocks[i]);    // fragment it
		for (int i = 1; i < 64; i += 2) arena_free(blocks[i]);
		CHECK(arena_free_bytes() == start_free);
	}

	// -- virtual -> physical -----------------------------------------------------
	CHECK(dma_phys((void*)0xFFFFFFFF80123000ull) == 0x123000ull);          // kernel image
	CHECK(dma_phys((void*)0x444400000ull) == 0x14400000ull);               // heap window
	CHECK(dma_phys((void*)0x440000000ull) == 0x10000000ull);
	CHECK(dma_phys((void*)(0x440000000ull + 128ull * 0x200000ull)) == 0x440000000ull + 128ull * 0x200000ull); // just past the window
	CHECK(dma_phys((void*)0x5000ull) == 0x5000ull);                        // identity below

	// -- tags ------------------------------------------------------------------------
	{
		bus_dma_tag_t t = nullptr;
		CHECK(bus_dma_tag_create(nullptr, 3, 0, BUS_SPACE_MAXADDR, BUS_SPACE_MAXADDR, nullptr, nullptr,
		                         4096, 1, 4096, 0, nullptr, nullptr, &t) == EINVAL);     // alignment 3
		CHECK(bus_dma_tag_create(nullptr, 1, 100, BUS_SPACE_MAXADDR, BUS_SPACE_MAXADDR, nullptr, nullptr,
		                         4096, 1, 4096, 0, nullptr, nullptr, &t) == EINVAL);     // boundary 100
		CHECK(bus_dma_tag_create(nullptr, 1, 0, BUS_SPACE_MAXADDR, BUS_SPACE_MAXADDR, nullptr, nullptr,
		                         4096, 1, 4096, 0, nullptr, nullptr, nullptr) == EINVAL);
		bus_dma_tag_t parent = make_tag(128, 0, 0xFFFFFFFFull, 1 << 20, 8, 4096);
		bus_dma_tag_t child = nullptr;
		CHECK(bus_dma_tag_create(parent, 16, 0, BUS_SPACE_MAXADDR, BUS_SPACE_MAXADDR, nullptr, nullptr,
		                         4096, 1, 4096, 0, nullptr, nullptr, &child) == 0);
		CHECK(child->lowaddr == 0xFFFFFFFFull && child->alignment == 128);                // inherits the stricter
		bus_dma_tag_destroy(child); bus_dma_tag_destroy(parent);
	}

	// -- bus_dmamem_alloc: the descriptor rings --------------------------------------------
	{
		bus_dma_tag_t t = make_tag(4096, 0, BUS_SPACE_MAXADDR, 16384, 1, 16384);
		void* ring = nullptr; bus_dmamap_t map = nullptr;
		CHECK(bus_dmamem_alloc(t, &ring, BUS_DMA_ZERO | BUS_DMA_NOWAIT, &map) == 0);
		CHECK(ring && map && aligned(ring, 4096));
		bool zero = true;
		for (int i = 0; i < 16384; ++i) if (((char*)ring)[i]) zero = false;
		CHECK(zero);
		CHECK(bus_dmamap_load(t, map, ring, 16384, capture, nullptr, 0) == 0);
		CHECK(g_cb_nseg == 1 && g_cb_segs[0].ds_len == 16384 && g_cb_segs[0].ds_addr == dma_phys(ring));
		bus_dmamap_sync(t, map, BUS_DMASYNC_PREREAD | BUS_DMASYNC_PREWRITE);
		bus_dmamap_unload(t, map);
		CHECK(map->nsegments == 0);
		bus_dmamem_free(t, ring, map);
		bus_dma_tag_destroy(t);
		CHECK(arena_free_bytes() == start_free);
	}

	// -- bus_dmamap_load: splitting at segment size and boundary -----------------------------
	{
		char* buffer = (char*)arena_alloc(20000, 4096);
		bus_dmamap_t map = nullptr;
		bus_dma_tag_t t = make_tag(1, 0, BUS_SPACE_MAXADDR, 20000, 8, 4096);
		CHECK(bus_dmamap_create(t, 0, &map) == 0);
		g_cb_calls = 0;
		CHECK(bus_dmamap_load(t, map, buffer, 10000, capture, nullptr, 0) == 0);
		CHECK(g_cb_calls == 1 && g_cb_error == 0 && g_cb_nseg == 3);                  // 4096 + 4096 + 1808
		CHECK(g_cb_segs[0].ds_len == 4096 && g_cb_segs[1].ds_len == 4096 && g_cb_segs[2].ds_len == 1808);
		CHECK(g_cb_segs[1].ds_addr == g_cb_segs[0].ds_addr + 4096);
		bus_dma_tag_destroy(t);

		t = make_tag(1, 4096, BUS_SPACE_MAXADDR, 20000, 8, 8192);                      // 4 KiB boundary
		CHECK(bus_dmamap_load(t, map, buffer + 1000, 5000, capture, nullptr, 0) == 0);
		CHECK(g_cb_nseg == 2 && g_cb_segs[0].ds_len == 3096 && g_cb_segs[1].ds_len == 1904);
		bus_dma_tag_destroy(t);

		t = make_tag(1, 0, BUS_SPACE_MAXADDR, 20000, 2, 4096);                         // only 2 segments allowed
		g_cb_calls = 0;
		CHECK(bus_dmamap_load(t, map, buffer, 10000, capture, nullptr, 0) == EFBIG);
		CHECK(g_cb_calls == 1 && g_cb_error == EFBIG && g_cb_nseg == 0);
		bus_dma_tag_destroy(t);

		t = make_tag(1, 0, 0x1000, 20000, 8, 4096);                                    // card reaches below 4 KiB only
		CHECK(bus_dmamap_load(t, map, buffer, 100, nullptr, nullptr, 0) == EINVAL);    // would need a bounce buffer
		bus_dma_tag_destroy(t);
		t = make_tag(1, 0, BUS_SPACE_MAXADDR, 1000, 8, 4096);
		CHECK(bus_dmamap_load(t, map, buffer, 2000, nullptr, nullptr, 0) == EINVAL);   // larger than maxsize
		bus_dma_tag_destroy(t);
		bus_dmamap_destroy(t, map);
		arena_free(buffer);
	}

	// -- bus_dmamap_load_mbuf_sg: the transmit path -------------------------------------------
	{
		bus_dma_tag_t t = make_tag(1, 0, BUS_SPACE_MAXADDR, 65535, 4, 4096);
		bus_dmamap_t map = nullptr;
		CHECK(bus_dmamap_create(t, 0, &map) == 0);
		struct mbuf* a = m_gethdr(M_NOWAIT, MT_DATA);
		struct mbuf* b = m_getjcl(M_NOWAIT, MT_DATA, 0, MCLBYTES);
		struct mbuf* empty = m_get(M_NOWAIT, MT_DATA);
		struct mbuf* c = m_getjcl(M_NOWAIT, MT_DATA, 0, MJUMPAGESIZE);
		a->m_len = 60; b->m_len = 1500; empty->m_len = 0; c->m_len = 3000;
		a->m_next = b; b->m_next = empty; empty->m_next = c;
		bus_dma_segment_t segs[BUS_DMA_MAX_SEGMENTS];
		int n = -1;
		CHECK(bus_dmamap_load_mbuf_sg(t, map, a, segs, &n, 0) == 0);
		CHECK(n == 3);                                                                   // the empty mbuf adds nothing
		CHECK(segs[0].ds_len == 60 && segs[0].ds_addr == dma_phys(a->m_data));
		CHECK(segs[1].ds_len == 1500 && segs[1].ds_addr == dma_phys(b->m_data));
		CHECK(segs[2].ds_len == 3000 && segs[2].ds_addr == dma_phys(c->m_data));
		bus_dma_tag_destroy(t);
		t = make_tag(1, 0, BUS_SPACE_MAXADDR, 65535, 2, 4096);                           // too few segments: caller must m_collapse
		CHECK(bus_dmamap_load_mbuf_sg(t, map, a, segs, &n, 0) == EFBIG && n == 0);
		struct mbuf* flat = m_collapse(a, M_NOWAIT, 2);
		CHECK(flat && flat->m_next == nullptr);
		CHECK(bus_dmamap_load_mbuf_sg(t, map, flat, segs, &n, 0) == 0 && n == 2);        // 4560 bytes, 4096 per segment
		CHECK(segs[0].ds_len == 4096 && segs[1].ds_len == 464);
		m_freem(flat);
		bus_dma_tag_destroy(t);
		bus_dmamap_destroy(t, map);
		CHECK(arena_free_bytes() == start_free);                                         // nothing leaked
	}

	printf("dma: %d checks, %d failures\n", checks, failures);
	return failures == 0 ? 0 : 1;
}
