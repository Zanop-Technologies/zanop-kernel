// Host test for the unmodified FreeBSD virtqueue.c (dev/virtio/virtqueue.c) and
// the compat pieces it needs: sglist, contigmalloc, the virtio bus methods.
// A fake "device" drives the rings the way a virtio backend does: it reads the
// available ring, writes the used ring and bumps used->idx.
#include "host_sym.h"
#include "zanop_freebsd.h"
#include <dev/virtio/virtio_ring.h>
#include <dev/virtio/virtqueue.h>
#include <dev/virtio/virtio_config.h>

extern "C" int host_printf(const char*, ...) __asm__(HOST_SYM("printf"));
extern "C" void* calloc(unsigned long, unsigned long);
extern "C" void host_free(void*) __asm__(HOST_SYM("free"));

static int g_failures = 0, g_checks = 0, g_live = 0;
#define CHECK(condition) do { ++g_checks; if (!(condition)) { ++g_failures; \
	host_printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); } } while (0)

namespace freebsd {
void* malloc(size_t size, struct malloc_type*, int) { ++g_live; return calloc(1, size); }
void  free(void* p, struct malloc_type*) { if (p) { --g_live; host_free(p); } }
int printf(const char*, ...) { return 0; }
// device.cpp is linked for the bus methods only; PCI access is never used.
uint32_t pci_read_config(device_t, int, int) { return 0; }
void pci_write_config(device_t, int, uint32_t, int) {}
bus_addr_t pci_map_bar(device_t, int) { return 0; }
}
MALLOC_DEFINE(M_DEVBUF, "devbuf", "device buffers");

// ---- a fake virtio bus (what virtio_pci provides to its child) --------------------
static int g_notifies, g_last_queue = -1;
static void fakebus_notify_vq(device_t, uint16_t queue) { ++g_notifies; g_last_queue = queue; }
static int g_indirect_ok = 1;
static int fakebus_with_feature(device_t, uint64_t feature) { return g_indirect_ok && feature == VIRTIO_RING_F_INDIRECT_DESC; }
static int fakebus_probe(device_t) { return -1; }
static int fakebus_attach(device_t dev) { (void)device_add_child(dev, nullptr, -1); return 0; }
static device_method_t fakebus_methods[] = {
	DEVMETHOD(device_probe, fakebus_probe), DEVMETHOD(device_attach, fakebus_attach),
	DEVMETHOD(virtio_bus_notify_vq, fakebus_notify_vq),
	DEVMETHOD(virtio_bus_with_feature, fakebus_with_feature), DEVMETHOD_END
};
static driver_t fakebus_driver = { "fakebus", fakebus_methods, 8 };

// ---- helpers ------------------------------------------------------------------------
struct ring_view {
	struct vring_desc* desc; struct vring_avail* avail; struct vring_used* used;
};
static ring_view view(struct virtqueue* vq) {
	return { reinterpret_cast<struct vring_desc*>(virtqueue_desc_paddr(vq)),
	         reinterpret_cast<struct vring_avail*>(virtqueue_avail_paddr(vq)),
	         reinterpret_cast<struct vring_used*>(virtqueue_used_paddr(vq)) };
}
// What a backend does when it finishes a request.
static void device_complete(struct virtqueue* vq, uint16_t head, uint32_t len) {
	ring_view r = view(vq);
	const uint16_t slot = r.used->idx % virtqueue_size(vq);
	r.used->ring[slot].id = head;
	r.used->ring[slot].len = len;
	r.used->idx++;
}

static int g_intr_calls;
static void vq_intr_cb(void*) { ++g_intr_calls; }

int main() {
	device_t bus = nullptr, kid = nullptr;
	// Build bus -> child by hand: the fake bus is not probed through PCI here.
	static struct device busdev; bus = &busdev; bus->driver = &fakebus_driver;
	kid = device_add_child(bus, nullptr, -1);
	CHECK(kid != nullptr && device_get_parent(kid) == bus);

	struct virtqueue* vq = nullptr;
	struct vq_alloc_info info;
	VQ_ALLOC_INFO_INIT(&info, 0, vq_intr_cb, nullptr, &vq, "test vq");

	// Size must be a power of two and fit; an odd size is refused.
	CHECK(virtqueue_alloc(bus, 3, 6, 4096, 0xFFFFFFFFull, &info, &vq) != 0);
	CHECK(virtqueue_alloc(bus, 3, 8, 4096, 0xFFFFFFFFull, &info, &vq) == 0 && vq != nullptr);
	CHECK(virtqueue_size(vq) == 8 && virtqueue_index(vq) == 3);
	CHECK(virtqueue_empty(vq) && !virtqueue_full(vq) && virtqueue_nused(vq) == 0);
	CHECK((virtqueue_paddr(vq) & 4095) == 0);                        // ring is page aligned
	ring_view r = view(vq);
	CHECK(reinterpret_cast<uintptr_t>(r.used) % 4096 == 0);          // used ring on the align boundary
	CHECK(r.avail->idx == 0 && r.used->idx == 0);

	// ---- a two-segment request: one device-readable (out), one writable (in) ----
	// Physical addresses are arbitrary here (the fake device never touches
	// them); keeping them non-adjacent stops sglist from merging the segments.
	static char data[100];
	static char hdr[16] __attribute__((aligned(4096))), status[1] __attribute__((aligned(4096)));
	struct sglist_seg segs[3];
	struct sglist sg; sglist_init(&sg, 3, segs);
	CHECK(sglist_append(&sg, hdr, sizeof(hdr)) == 0);
	CHECK(sglist_append(&sg, data, sizeof(data)) == 0);
	CHECK(sglist_append(&sg, status, sizeof(status)) == 0);
	CHECK(sg.sg_nseg == 3);
	// adjacent buffers do merge into one segment
	char pair[32]; struct sglist_seg ps[2]; struct sglist sp; sglist_init(&sp, 2, ps);
	CHECK(sglist_append(&sp, pair, 16) == 0 && sglist_append(&sp, pair + 16, 16) == 0 && sp.sg_nseg == 1);
	CHECK(sglist_length(&sp) == 32);
	// a full list refuses another segment and stays unchanged
	CHECK(sglist_append_phys(&sp, 0x900000ull, 8) == 0 && sglist_append_phys(&sp, 0xA00000ull, 8) == EFBIG);
	CHECK(sp.sg_nseg == 2);
	int cookie_a = 1;
	CHECK(virtqueue_enqueue(vq, &cookie_a, &sg, 2, 1) == 0);         // 2 readable, 1 writable
	CHECK(!virtqueue_empty(vq));
	r = view(vq);
	CHECK(r.avail->idx == 1);                                         // published to the device
	const uint16_t head = r.avail->ring[0];
	CHECK(r.desc[head].addr == reinterpret_cast<uint64_t>(hdr) && r.desc[head].len == sizeof(hdr));
	CHECK((r.desc[head].flags & VRING_DESC_F_NEXT) && !(r.desc[head].flags & VRING_DESC_F_WRITE));
	const uint16_t second = r.desc[head].next;
	CHECK(r.desc[second].addr == reinterpret_cast<uint64_t>(data) && !(r.desc[second].flags & VRING_DESC_F_WRITE));
	const uint16_t third = r.desc[second].next;
	CHECK((r.desc[third].flags & VRING_DESC_F_WRITE) && !(r.desc[third].flags & VRING_DESC_F_NEXT));
	CHECK(virtqueue_nused(vq) == 0);                                  // nothing completed yet
	CHECK(virtqueue_dequeue(vq, nullptr) == nullptr);

	// notify goes through the parent bus' virtio_bus_notify_vq method
	virtqueue_notify(vq);
	CHECK(g_notifies == 1 && g_last_queue == 3);       // via the bus' virtio_bus_notify_vq

	// the device completes it
	device_complete(vq, head, 77);
	CHECK(virtqueue_nused(vq) == 1);
	uint32_t len = 0;
	CHECK(virtqueue_dequeue(vq, &len) == &cookie_a && len == 77);
	CHECK(virtqueue_empty(vq) && virtqueue_nused(vq) == 0);          // descriptors returned

	// ---- fill the ring: 8 one-segment requests, the ninth does not fit ----
	int cookies[9];
	struct sglist_seg one[1]; struct sglist s1; sglist_init(&s1, 1, one);
	CHECK(sglist_append(&s1, data, 8) == 0);
	for (int i = 0; i < 8; ++i) CHECK(virtqueue_enqueue(vq, &cookies[i], &s1, 1, 0) == 0);
	CHECK(virtqueue_full(vq));
	CHECK(virtqueue_enqueue(vq, &cookies[8], &s1, 1, 0) == ENOSPC);
	CHECK(view(vq).avail->idx == 9);

	// a request that needs more descriptors than are free is refused
	struct sglist_seg many[4]; struct sglist sgm; sglist_init(&sgm, 4, many);
	for (int i = 0; i < 4; ++i) CHECK(sglist_append_phys(&sgm, 0x100000ull + i * 0x2000, 16) == 0);
	CHECK(virtqueue_enqueue(vq, &cookies[8], &sgm, 4, 0) == ENOSPC);

	// drain the first four, the device completes them in order
	r = view(vq);
	for (int i = 0; i < 4; ++i) device_complete(vq, r.avail->ring[i + 1], 0);
	for (int i = 0; i < 4; ++i) CHECK(virtqueue_dequeue(vq, nullptr) == &cookies[i]);
	CHECK(!virtqueue_full(vq));

	// outstanding buffers come back through drain, then the queue is empty
	int last = 0, drained = 0;
	void* c;
	while ((c = virtqueue_drain(vq, &last)) != nullptr) ++drained;
	CHECK(drained == 4);
	CHECK(virtqueue_empty(vq));

	// ---- interrupts: enable reports pending work, disable suppresses ----
	virtqueue_disable_intr(vq);
	CHECK(view(vq).avail->flags & VRING_AVAIL_F_NO_INTERRUPT);
	CHECK(virtqueue_enable_intr(vq) == 0);                            // nothing pending: armed
	CHECK(!(view(vq).avail->flags & VRING_AVAIL_F_NO_INTERRUPT));
	int cookie_b = 2;
	CHECK(virtqueue_enqueue(vq, &cookie_b, &s1, 1, 0) == 0);
	r = view(vq);
	device_complete(vq, r.avail->ring[r.avail->idx - 1 & 7], 5);
	virtqueue_disable_intr(vq);
	CHECK(virtqueue_enable_intr(vq) != 0);                            // work arrived while it was off
	CHECK(virtqueue_intr_filter(vq) == 1);                            // pending -> run the handler
	virtqueue_intr(vq);
	CHECK(g_intr_calls == 1);
	CHECK(virtqueue_dequeue(vq, nullptr) == &cookie_b);

	virtqueue_free(vq);
	CHECK(g_live == 0);                                               // everything released

	// ---- indirect descriptors: a 3-segment request takes one ring slot ----
	struct virtqueue* ivq = nullptr; struct vq_alloc_info iinfo;
	VQ_ALLOC_INFO_INIT(&iinfo, 4, vq_intr_cb, nullptr, &ivq, "indirect vq");
	CHECK(virtqueue_alloc(bus, 1, 4, 4096, 0xFFFFFFFFull, &iinfo, &ivq) == 0);
	struct sglist_seg isg_segs[3]; struct sglist isg; sglist_init(&isg, 3, isg_segs);
	for (int i = 0; i < 3; ++i) CHECK(sglist_append_phys(&isg, 0x200000ull + i * 0x3000, 64) == 0);
	int cookie_c = 3;
	CHECK(virtqueue_enqueue(ivq, &cookie_c, &isg, 2, 1) == 0);
	ring_view ir = view(ivq);
	const uint16_t ihead = ir.avail->ring[0];
	CHECK(ir.desc[ihead].flags & VRING_DESC_F_INDIRECT);             // one descriptor...
	CHECK(ir.desc[ihead].len == 3 * sizeof(struct vring_desc));       // ...pointing at a table of 3
	struct vring_desc* table = reinterpret_cast<struct vring_desc*>(ir.desc[ihead].addr);
	CHECK(table[0].addr == 0x200000ull && (table[0].flags & VRING_DESC_F_NEXT));
	CHECK(table[2].addr == 0x206000ull && (table[2].flags & VRING_DESC_F_WRITE) && !(table[2].flags & VRING_DESC_F_NEXT));
	// four such requests fit in a 4-entry ring (3 descriptors each would not)
	int more[3];
	for (int i = 0; i < 3; ++i) CHECK(virtqueue_enqueue(ivq, &more[i], &isg, 2, 1) == 0);
	CHECK(virtqueue_full(ivq));
	device_complete(ivq, ihead, 9);
	uint32_t ilen = 0;
	CHECK(virtqueue_dequeue(ivq, &ilen) == &cookie_c && ilen == 9);
	virtqueue_free(ivq);
	CHECK(g_live == 0);

	host_printf("virtqueue: %d checks, %d failures\n", g_checks, g_failures);
	return g_failures != 0;
}
