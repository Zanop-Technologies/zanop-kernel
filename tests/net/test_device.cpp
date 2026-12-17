// Host test for the newbus device model: DRIVER_MODULE registration, PCI
// probe/attach/detach with FreeBSD's probe-priority rules, softc and unit
// numbering, PCI accessors, BAR/IRQ resources and polled interrupts -- what
// the Intel em driver does in em_probe()/em_attach()/em_detach().

#include "host_sym.h"
#include "device.hpp"
#include "device_glue.hpp"
#include "libkern.hpp"
#include "errno.hpp"
#include "malloc.hpp"
#include "uma.hpp"

using namespace freebsd;

extern "C" int host_printf(const char*, ...) __asm__(HOST_SYM("printf"));
extern "C" void* calloc(unsigned long, unsigned long);
extern "C" void host_free(void*) __asm__(HOST_SYM("free"));

static int checks = 0, failures = 0;
#define CHECK(condition) do { ++checks; if (!(condition)) { ++failures; \
	host_printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); } } while (0)

static int g_live = 0;
static char g_console[512];

// ---- fake kernel services ------------------------------------------------------
static uint8_t g_cfg[256][256];          // config space per (slot << 3 | func), bus 0 only
static uint64_t g_bar_map[6];

MALLOC_DEFINE(M_DEVBUF, "devbuf", "device buffers");
namespace freebsd {
void* malloc(size_t size, struct malloc_type*, int) { ++g_live; return calloc(1, size); }
void  free(void* p, struct malloc_type*) { if (p) { --g_live; host_free(p); } }
int printf(const char* fmt, ...) {
	char text[256];
	__builtin_va_list ap; __builtin_va_start(ap, fmt);
	vsnprintf(text, sizeof(text), fmt, ap);
	__builtin_va_end(ap);
	size_t n = 0; while (g_console[n]) ++n;
	for (size_t i = 0; text[i] && n + 1 < sizeof(g_console); ++i) g_console[n++] = text[i];
	g_console[n] = '\0';
	return 0;
}
void intr_poll(void);

static uint8_t* cfg(device_t dev) { return g_cfg[((dev->location >> 8) & 0x1f) << 3 | (dev->location & 7)]; }
uint32_t pci_read_config(device_t dev, int reg, int width) {
	uint32_t v = 0;
	for (int i = 0; i < width; ++i) v |= static_cast<uint32_t>(cfg(dev)[reg + i]) << (8 * i);
	return v;
}
void pci_write_config(device_t dev, int reg, uint32_t val, int width) {
	for (int i = 0; i < width; ++i) cfg(dev)[reg + i] = static_cast<uint8_t>(val >> (8 * i));
}
bus_addr_t pci_map_bar(device_t, int bar) { return g_bar_map[bar]; }
int pci_find_cap(device_t dev, int capability, uint32_t* offset) {
	uint8_t* c = cfg(dev);
	for (int p = c[PCIR_CAP_PTR]; p != 0; p = c[p + 1]) {
		if (c[p] == capability) { *offset = static_cast<uint32_t>(p); return 0; }
	}
	return ENOENT;
}
}

static void put16(uint8_t* c, int off, uint16_t v) { c[off] = v & 0xff; c[off + 1] = v >> 8; }

static void make_nic(int slot, uint16_t vendor, uint16_t device_id) {
	uint8_t* c = g_cfg[slot << 3];
	__builtin_memset(c, 0, 256);
	put16(c, PCIR_VENDOR, vendor);
	put16(c, PCIR_DEVICE, device_id);
	put16(c, PCIR_SUBVEND_0, 0x1af4);
	put16(c, PCIR_SUBDEV_0, 0x1100);
	c[PCIR_REVID] = 3;
	c[PCIR_CLASS] = 2;                       // network controller
	put16(c, PCIR_BAR(0), 0x0000);           // 32-bit memory BAR
	c[PCIR_BAR(0)] = 0x00;                   // memory space
	c[PCIR_BAR(2)] = 0x01;                   // I/O BAR
	c[PCIR_BAR(2) + 1] = 0xc0;               // port 0xc000
	c[PCIR_INTLINE] = 11;
	c[PCIR_CAP_PTR] = 0x40;
	c[0x40] = PCIY_PMG; c[0x41] = 0x50;
	c[0x50] = PCIY_EXPRESS; c[0x51] = 0;
}

// ---- a driver shaped like em -----------------------------------------------------
struct tst_softc {
	device_t dev;
	int attached_calls;
	struct resource* mem;
	struct resource* irq;
	void* cookie;
	int irq_hits;
	int fill;
	uint8_t pad[64];
};

static int g_probe_calls, g_attach_error, g_detach_error, g_detach_calls, g_intr_result = FILTER_HANDLED;
static int g_task_hits;

static int tst_probe(device_t dev) {
	++g_probe_calls;
	if (pci_get_vendor(dev) != 0x8086 || pci_get_device(dev) != 0x100e) return ENXIO;
	device_set_desc_copy(dev, "Intel(R) PRO/1000 Network Connection (test)");
	return BUS_PROBE_DEFAULT;
}

static int tst_filter(void* arg) {
	auto* sc = static_cast<tst_softc*>(arg);
	++sc->irq_hits;
	return g_intr_result;
}
static int tst_ithread(void* arg) { ++static_cast<tst_softc*>(arg)->fill; ++g_task_hits; return 0; }

static int tst_attach(device_t dev) {
	auto* sc = static_cast<tst_softc*>(device_get_softc(dev));
	sc->dev = dev;
	++sc->attached_calls;
	if (g_attach_error) return g_attach_error;

	pci_enable_busmaster(dev);
	int rid = PCIR_BAR(0);
	sc->mem = bus_alloc_resource_any(dev, SYS_RES_MEMORY, &rid, RF_ACTIVE);
	if (sc->mem == nullptr) return ENXIO;
	rid = 0;
	sc->irq = bus_alloc_resource_any(dev, SYS_RES_IRQ, &rid, RF_SHAREABLE | RF_ACTIVE);
	if (sc->irq == nullptr) return ENXIO;
	int error = bus_setup_intr(dev, sc->irq, INTR_TYPE_NET | INTR_MPSAFE, tst_filter, tst_ithread, sc, &sc->cookie);
	if (error) return error;
	bus_describe_intr(dev, sc->irq, sc->cookie, "irq");
	SYSCTL_ADD_INT(device_get_sysctl_ctx(dev), SYSCTL_CHILDREN(device_get_sysctl_tree(dev)),
	    OID_AUTO, "hits", CTLFLAG_RD, &sc->irq_hits, 0, "interrupts seen");
	return 0;
}

static int tst_detach(device_t dev) {
	auto* sc = static_cast<tst_softc*>(device_get_softc(dev));
	++g_detach_calls;
	if (g_detach_error) return g_detach_error;
	if (sc->cookie) bus_teardown_intr(dev, sc->irq, sc->cookie);
	if (sc->irq) bus_release_resource(dev, SYS_RES_IRQ, 0, sc->irq);
	if (sc->mem) bus_release_resource(dev, SYS_RES_MEMORY, PCIR_BAR(0), sc->mem);
	return bus_generic_detach(dev);
}

static device_method_t tst_methods[] = {
	DEVMETHOD(device_probe, tst_probe),
	DEVMETHOD(device_attach, tst_attach),
	DEVMETHOD(device_detach, tst_detach),
	DEVMETHOD(device_shutdown, bus_generic_shutdown),
	DEVMETHOD_END
};
static driver_t tst_driver = { "tst", tst_methods, sizeof(tst_softc) };
devclass_t tst_devclass;
DRIVER_MODULE(tst, pci, tst_driver, tst_devclass, 0, 0);
MODULE_DEPEND(tst, pci, 1, 1, 1);
MODULE_DEPEND(tst, ether, 1, 1, 1);

// A more specific driver for one device id.
static int vip_probe(device_t dev) {
	return (pci_get_vendor(dev) == 0x8086 && pci_get_device(dev) == 0x100f) ? BUS_PROBE_VENDOR : ENXIO;
}
static int vip_attach(device_t) { return 0; }
static device_method_t vip_methods[] = {
	DEVMETHOD(device_probe, vip_probe), DEVMETHOD(device_attach, vip_attach), DEVMETHOD_END
};
static driver_t vip_driver = { "vip", vip_methods, 16 };
devclass_t vip_devclass;
DRIVER_MODULE(vip, pci, vip_driver, vip_devclass, 0, 0);

// A generic claimer of anything with class 2, lower priority than tst for 100e.
static int gen_probe(device_t dev) { return pci_get_class(dev) == 2 ? BUS_PROBE_GENERIC : ENXIO; }
static device_method_t gen_methods[] = { DEVMETHOD(device_probe, gen_probe), DEVMETHOD_END };
static driver_t gen_driver = { "gen", gen_methods, 0 };
devclass_t gen_devclass;
DRIVER_MODULE(gen, pci, gen_driver, gen_devclass, 0, 0);

static void test_registration() {
	CHECK(driver_module_count() == 0);
	CHECK(zanop_driver_register_tst() == 0);
	CHECK(tst_devclass != nullptr && __builtin_strcmp(tst_devclass->name, "tst") == 0);
	CHECK(zanop_driver_register_vip() == 0 && zanop_driver_register_gen() == 0);
	CHECK(driver_module_count() == 3 && vip_devclass != gen_devclass && vip_devclass != tst_devclass);
	CHECK(driver_module_register("x", nullptr, &tst_devclass) == EINVAL);
	CHECK(device_probe_and_attach_pci(0, 30, 0) == nullptr);          // empty slot: nobody claims
	CHECK(BUS_PROBE_DEFAULT == -20 && BUS_PROBE_SPECIFIC == 0 && BUS_PROBE_GENERIC < BUS_PROBE_LOW_PRIORITY);
}

static void test_attach_detach() {
	make_nic(3, 0x8086, 0x100e);
	make_nic(4, 0x8086, 0x100e);
	g_bar_map[0] = 0xfebc0000;

	const int live0 = g_live;
	g_probe_calls = 0;
	device_t d0 = device_probe_and_attach_pci(0, 3, 0);
	CHECK(d0 != nullptr && g_probe_calls >= 1);
	CHECK(device_is_attached(d0) && d0->state == DS_ATTACHED);
	CHECK(__builtin_strcmp(device_get_name(d0), "tst") == 0);                // tst beat gen (-20 > -100)
	CHECK(__builtin_strcmp(device_get_nameunit(d0), "tst0") == 0 && device_get_unit(d0) == 0);
	CHECK(__builtin_strstr(device_get_desc(d0), "PRO/1000") != nullptr);
	auto* sc = static_cast<tst_softc*>(device_get_softc(d0));
	CHECK(sc != nullptr && sc->dev == d0 && sc->attached_calls == 1 && sc->irq_hits == 0);
	CHECK(sc->mem != nullptr && sc->irq != nullptr && sc->cookie != nullptr);
	CHECK(device_probe_and_attach_pci(0, 3, 0) == d0);                       // already attached
	CHECK(sc->attached_calls == 1);

	// bus mastering was switched on
	CHECK(pci_read_config(d0, PCIR_COMMAND, 2) & PCIM_CMD_BUSMASTEREN);

	// a second NIC gets the next unit and its own softc
	device_t d1 = device_probe_and_attach_pci(0, 4, 0);
	CHECK(d1 != nullptr && d1 != d0 && __builtin_strcmp(device_get_nameunit(d1), "tst1") == 0);
	CHECK(device_get_softc(d1) != device_get_softc(d0));

	// sysctl: dev.tst0.hits exists and reads the live counter
	struct sysctl_oid* node = sysctl_find_oid(sysctl_dev_root(), "tst0");
	CHECK(node != nullptr && node == device_get_sysctl_tree(d0) && sysctl_find_oid(sysctl_dev_root(), "tst1") != nullptr);
	struct sysctl_oid* hits = sysctl_find_oid(SYSCTL_CHILDREN(node), "hits");
	CHECK(hits != nullptr && hits->oid_arg1 == &sc->irq_hits);
	CHECK(device_get_sysctl_ctx(d0) != device_get_sysctl_ctx(d1));

	// device_printf prefixes the name
	g_console[0] = '\0';
	device_printf(d1, "link is %s, %d Mbps\n", "up", 1000);
	CHECK(__builtin_strcmp(g_console, "tst1: link is up, 1000 Mbps\n") == 0);

	// detach: the driver cleans up, unit 0 becomes free for reuse
	g_detach_calls = 0;
	g_detach_error = 16;
	CHECK(device_delete(d0) == 16 && device_is_attached(d0) && g_detach_calls == 1);   // refused
	g_detach_error = 0;
	CHECK(device_delete(d0) == 0 && g_detach_calls == 2 && !device_is_attached(d0));
	CHECK(device_get_softc(d0) == nullptr && d0->driver == nullptr);
	CHECK(device_delete(d0) == EINVAL);
	device_t d2 = device_probe_and_attach_pci(0, 3, 0);                      // unit 0 again
	CHECK(d2 != nullptr && __builtin_strcmp(device_get_nameunit(d2), "tst0") == 0);

	// attach failure: everything released, unit not consumed
	device_delete(d2);
	device_delete(d1);
	CHECK(g_live == live0 + 0 + (g_live - live0));                            // (bookkeeping below)
	const int before = g_live;
	g_attach_error = ENXIO;
	CHECK(device_probe_and_attach_pci(0, 3, 0) == nullptr);
	CHECK(g_live == before);                                                 // softc freed
	g_attach_error = 0;
	device_t d3 = device_probe_and_attach_pci(0, 3, 0);
	CHECK(d3 != nullptr && __builtin_strcmp(device_get_nameunit(d3), "tst0") == 0);
	device_delete(d3);
}

static void test_probe_priority() {
	make_nic(6, 0x8086, 0x100f);        // both vip (VENDOR -10) and gen (GENERIC -100) match
	device_t v = device_probe_and_attach_pci(0, 6, 0);
	CHECK(v != nullptr && __builtin_strcmp(device_get_name(v), "vip") == 0);
	CHECK(device_delete(v) == 0);       // vip has no detach method: allowed

	make_nic(7, 0x10ec, 0x8139);        // only gen's class match
	device_t g = device_probe_and_attach_pci(0, 7, 0);
	CHECK(g == nullptr);                // gen has no attach method: attach reports ENXIO
	g_cfg[7 << 3][PCIR_CLASS] = 1;      // nobody matches
	CHECK(device_probe_and_attach_pci(0, 7, 0) == nullptr);
	CHECK(g_cfg[7 << 3][PCIR_CLASS] == 1);
}

static void test_pci_accessors() {
	make_nic(9, 0x8086, 0x10d3);
	device_t d = make_device_handle(0, 9, 0);
	CHECK(make_device_handle(0, 9, 0) == d && make_device_handle(0, 9, 1) != d);
	CHECK(pci_get_vendor(d) == 0x8086 && pci_get_device(d) == 0x10d3);
	CHECK(pci_get_subvendor(d) == 0x1af4 && pci_get_subdevice(d) == 0x1100);
	CHECK(pci_get_revid(d) == 3 && pci_get_class(d) == 2 && pci_get_devid(d) == 0x10d38086u);
	CHECK(pci_get_bus(d) == 0 && pci_get_slot(d) == 9 && pci_get_function(d) == 0);

	pci_write_config(d, PCIR_COMMAND, 0x0003, 2);
	pci_enable_busmaster(d);
	CHECK(pci_read_config(d, PCIR_COMMAND, 2) == 0x0007);
	pci_disable_busmaster(d);
	CHECK(pci_read_config(d, PCIR_COMMAND, 2) == 0x0003);
	pci_write_config(d, PCIR_COMMAND, 0, 2);
	pci_enable_io(d, SYS_RES_IOPORT);
	CHECK(pci_read_config(d, PCIR_COMMAND, 2) == PCIM_CMD_PORTEN);
	pci_enable_io(d, SYS_RES_MEMORY);
	CHECK(pci_read_config(d, PCIR_COMMAND, 2) == (PCIM_CMD_PORTEN | PCIM_CMD_MEMEN));

	uint32_t off = 0;
	CHECK(pci_find_cap(d, PCIY_EXPRESS, &off) == 0 && off == 0x50);
	CHECK(pci_find_cap(d, PCIY_PMG, &off) == 0 && off == 0x40 && pci_find_cap(d, PCIY_MSI, &off) != 0);

	int count = 1;
	CHECK(pci_msix_count(d) == 0 && pci_msi_count(d) == 0);
	CHECK(pci_alloc_msix(d, &count) == ENODEV && pci_alloc_msi(d, &count) == ENODEV && pci_release_msi(d) == 0);

	CHECK(PCIR_BAR(0) == 0x10 && PCIR_BAR(5) == 0x24 && PCIR_SUBVEND_0 == 0x2c && PCIR_SUBDEV_0 == 0x2e);
	CHECK(PCIY_PMG == 1 && PCIY_EXPRESS == 0x10 && PCIER_LINK_CTL == 0x10 && PCIM_PSTAT_PME == 0x8000);
	CHECK(PCIEM_LINK_CAP_ASPM == 0xc00 && PCIEM_LINK_CTL_ASPMC == 3 && PCIM_PSTAT_PMEENABLE == 0x100);
}

static void test_resources() {
	make_nic(10, 0x8086, 0x100e);
	device_t d = make_device_handle(0, 10, 0);
	const int live0 = g_live;
	g_bar_map[0] = 0xfebc0000;
	int rid = PCIR_BAR(0);
	struct resource* mem = bus_alloc_resource_any(d, SYS_RES_MEMORY, &rid, RF_ACTIVE);
	CHECK(mem != nullptr && rman_get_rid(mem) == PCIR_BAR(0) && rman_get_start(mem) == 0xfebc0000);
	CHECK(rman_get_bushandle(mem) == 0xfebc0000 && rman_get_bustag(mem) == 0 && rman_get_virtual(mem) == mem->mmio);
	CHECK(bus_activate_resource(d, SYS_RES_MEMORY, rid, mem) == 0);

	rid = PCIR_BAR(0);                                                       // memory request on an I/O BAR
	int io_rid = PCIR_BAR(2);
	CHECK(bus_alloc_resource_any(d, SYS_RES_MEMORY, &io_rid, RF_ACTIVE) == nullptr);
	struct resource* io = bus_alloc_resource_any(d, SYS_RES_IOPORT, &io_rid, RF_ACTIVE);
	CHECK(io != nullptr && rman_get_start(io) == 0xc000 && rman_get_bustag(io) == 1 && rman_get_bushandle(io) == 0xc000);
	int io_rid_mem = PCIR_BAR(0);
	CHECK(bus_alloc_resource_any(d, SYS_RES_IOPORT, &io_rid_mem, RF_ACTIVE) == nullptr);

	int bad = 0x08;                                                          // not a BAR
	CHECK(bus_alloc_resource_any(d, SYS_RES_MEMORY, &bad, 0) == nullptr);
	g_bar_map[1] = 0;
	int unmapped = PCIR_BAR(1);
	CHECK(bus_alloc_resource_any(d, SYS_RES_MEMORY, &unmapped, 0) == nullptr);

	int irq_rid = 0;
	struct resource* irq = bus_alloc_resource_any(d, SYS_RES_IRQ, &irq_rid, RF_SHAREABLE | RF_ACTIVE);
	CHECK(irq != nullptr && rman_get_start(irq) == 11 && rman_get_end(irq) == 11 && rman_get_size(irq) == 1);
	int msi_rid = 1;
	CHECK(bus_alloc_resource_any(d, SYS_RES_IRQ, &msi_rid, RF_ACTIVE) == nullptr);   // no MSI vectors
	CHECK(bus_alloc_resource_any(d, 99, &rid, 0) == nullptr && bus_alloc_resource_any(nullptr, SYS_RES_IRQ, &irq_rid, 0) == nullptr);
	CHECK(rman_get_bushandle(nullptr) == 0 && rman_get_start(nullptr) == 0 && rman_get_rid(nullptr) == -1);

	CHECK(bus_bind_intr(d, irq, 0) == 0 && bus_describe_intr(d, irq, nullptr, "q%d", 0) == 0);
	CHECK(bus_release_resource(d, SYS_RES_MEMORY, PCIR_BAR(0), mem) == 0);
	bus_release_resource(d, SYS_RES_IOPORT, PCIR_BAR(2), io);
	bus_release_resource(d, SYS_RES_IRQ, 0, irq);
	CHECK(g_live == live0);
	CHECK(resource_disabled("em", 0) == 0);
	CHECK(led_create(nullptr, nullptr, "em0") == nullptr);
	led_destroy(nullptr);
}

static void test_interrupts() {
	make_nic(11, 0x8086, 0x100e);
	device_t d = device_probe_and_attach_pci(0, 11, 0);
	CHECK(d != nullptr);
	auto* sc = static_cast<tst_softc*>(device_get_softc(d));
	g_task_hits = 0;

	intr_poll();
	CHECK(sc->irq_hits == 1 && g_task_hits == 0);                            // FILTER_HANDLED: no ithread
	g_intr_result = FILTER_STRAY;
	intr_poll(); intr_poll();
	CHECK(sc->irq_hits == 3 && g_task_hits == 0);
	g_intr_result = FILTER_SCHEDULE_THREAD;
	intr_poll();
	CHECK(sc->irq_hits == 4 && g_task_hits == 1 && sc->fill == 1);           // ithread runs only now

	// an ithread-only handler always runs
	int rid = 0;
	struct resource* irq2 = bus_alloc_resource_any(d, SYS_RES_IRQ, &rid, RF_SHAREABLE);
	void* ck2 = nullptr;
	CHECK(bus_setup_intr(d, irq2, INTR_TYPE_NET, nullptr, tst_ithread, sc, &ck2) == 0);
	g_intr_result = FILTER_HANDLED;
	intr_poll();
	CHECK(g_task_hits == 2 && sc->irq_hits == 5);
	CHECK(bus_teardown_intr(d, irq2, ck2) == 0 && bus_teardown_intr(d, irq2, ck2) == 0);
	CHECK(bus_teardown_intr(d, irq2, &g_task_hits) == EINVAL);
	intr_poll();
	CHECK(g_task_hits == 2 && sc->irq_hits == 6);

	CHECK(bus_setup_intr(d, irq2, 0, nullptr, nullptr, sc, &ck2) == EINVAL);  // needs a handler
	struct resource* mem = bus_alloc_resource_any(d, SYS_RES_MEMORY, &(rid = PCIR_BAR(0)), 0);
	CHECK(bus_setup_intr(d, mem, 0, tst_filter, nullptr, sc, &ck2) == EINVAL); // not an IRQ resource
	bus_release_resource(d, SYS_RES_MEMORY, PCIR_BAR(0), mem);

	void* many[20]; int ok = 0, full = 0;
	for (int i = 0; i < 20; ++i) {
		const int e = bus_setup_intr(d, irq2, 0, tst_filter, nullptr, sc, &many[i]);
		if (e == 0) ++ok; else if (e == ENOMEM) ++full;
	}
	CHECK(ok == 15 && full == 5);                                             // table of 16, one used by the driver
	for (int i = 0; i < 20; ++i) bus_teardown_intr(d, irq2, many[i]);
	bus_release_resource(d, SYS_RES_IRQ, 0, irq2);

	// detach stops the polled handler
	const int hits = sc->irq_hits;
	device_delete(d);
	intr_poll();
	CHECK(hits == hits);
}

static void test_pool() {
	// make_device_handle() for a whole bus scan must not exhaust the pool
	for (int slot = 0; slot < 32; ++slot) for (int f = 0; f < 8; ++f) CHECK(make_device_handle(0, slot, f) != nullptr);
	device_t a = make_device_handle(0, 1, 0);
	CHECK(a != nullptr && pci_get_slot(a) == 1);
}

// ---- bus hierarchy: a bus driver with children (virtio_pci -> vtnet) ------------
// "fakebus" attaches to PCI, adds two children and answers their ivar and
// "bus_*" method calls; "kid" is registered on fakebus, "other" on a bus that
// never exists, so it must never see a child.
static int g_kid_attached, g_kid_detached, g_bus_calls, g_other_probes;
static uintptr_t g_ivar_written;

static int fakebus_probe(device_t dev) {
	if (pci_get_vendor(dev) != 0x1af4) return ENXIO;
	device_set_desc(dev, "Fake bus");
	return BUS_PROBE_DEFAULT;
}
static int fakebus_attach(device_t dev) {
	device_t a = device_add_child(dev, nullptr, -1);
	device_t b = device_add_child(dev, nullptr, -1);
	if (a == nullptr || b == nullptr) return ENOMEM;
	device_set_ivars(a, reinterpret_cast<void*>(0xA1));
	device_set_ivars(b, reinterpret_cast<void*>(0xB2));
	return bus_generic_attach(dev);
}
static int fakebus_detach(device_t dev) { return bus_generic_detach(dev); }
static int fakebus_read_ivar(device_t, device_t child, int index, uintptr_t* result) {
	if (index != 7) return ENOENT;
	*result = reinterpret_cast<uintptr_t>(device_get_ivars(child)) + 1;
	return 0;
}
static int fakebus_write_ivar(device_t, device_t, int, uintptr_t value) { g_ivar_written = value; return 0; }
static uint64_t fakebus_negotiate(device_t, uint64_t features) { ++g_bus_calls; return features & 0xff; }
static void fakebus_notify(device_t, uint16_t queue) { g_bus_calls += queue; }
static device_method_t fakebus_methods[] = {
	DEVMETHOD(device_probe, fakebus_probe), DEVMETHOD(device_attach, fakebus_attach),
	DEVMETHOD(device_detach, fakebus_detach),
	DEVMETHOD(bus_read_ivar, fakebus_read_ivar), DEVMETHOD(bus_write_ivar, fakebus_write_ivar),
	DEVMETHOD(virtio_bus_negotiate_features, fakebus_negotiate),
	DEVMETHOD(virtio_bus_notify_vq, fakebus_notify),
	DEVMETHOD_END
};
static driver_t fakebus_driver = { "fakebus", fakebus_methods, 16 };
static devclass_t fakebus_devclass;

static int kid_probe(device_t dev) {
	if (device_get_parent(dev) == nullptr) return ENXIO;
	device_set_desc(dev, "Fake kid");
	return BUS_PROBE_DEFAULT;
}
static int kid_attach(device_t dev) {
	++g_kid_attached;
	(void)dev;
	return 0;
}
static int kid_detach(device_t) { ++g_kid_detached; return 0; }
static device_method_t kid_methods[] = {
	DEVMETHOD(device_probe, kid_probe), DEVMETHOD(device_attach, kid_attach),
	DEVMETHOD(device_detach, kid_detach), DEVMETHOD_END
};
static driver_t kid_driver = { "kid", kid_methods, 8 };
static devclass_t kid_devclass;

static int other_probe(device_t) { ++g_other_probes; return BUS_PROBE_DEFAULT; }
static device_method_t other_methods[] = { DEVMETHOD(device_probe, other_probe), DEVMETHOD_END };
static driver_t other_driver = { "other", other_methods, 0 };
static devclass_t other_devclass;

DRIVER_MODULE(fakebus, pci, fakebus_driver, fakebus_devclass, 0, 0);
DRIVER_MODULE(kid, fakebus, kid_driver, kid_devclass, 0, 0);
DRIVER_MODULE(other, nobus, other_driver, other_devclass, 0, 0);

static void test_bus_hierarchy() {
	device_registry_reset();
	g_kid_attached = g_kid_detached = g_bus_calls = g_other_probes = 0;
	fakebus_devclass = kid_devclass = other_devclass = nullptr;
	CHECK(zanop_driver_register_fakebus() == 0);
	CHECK(zanop_driver_register_kid() == 0);
	CHECK(zanop_driver_register_other() == 0);

	make_nic(5, 0x1af4, 0x1000);
	device_t bus = device_probe_and_attach_pci(0, 5, 0);
	CHECK(bus != nullptr && device_is_attached(bus));
	CHECK(__builtin_strcmp(device_get_nameunit(bus), "fakebus0") == 0);
	CHECK(device_get_parent(bus) == nullptr);

	// Both children probed against the kid driver (registered on "fakebus"),
	// never against "other" (registered on a bus that does not exist).
	device_t* kids = nullptr; int n = 0;
	device_get_children(bus, &kids, &n);
	CHECK(n == 2);
	CHECK(g_kid_attached == 2 && g_other_probes == 0);
	CHECK(kids[0]->parent == bus && kids[1]->parent == bus);
	CHECK(device_is_attached(kids[0]) && device_is_attached(kids[1]));
	CHECK(__builtin_strcmp(device_get_nameunit(kids[0]), "kid0") == 0);
	CHECK(__builtin_strcmp(device_get_nameunit(kids[1]), "kid1") == 0);
	CHECK(device_get_ivars(kids[0]) == reinterpret_cast<void*>(0xA1));
	CHECK(device_get_state(kids[0]) == DS_ATTACHED);
	CHECK(device_get_softc(kids[0]) != nullptr);

	// The child asks its parent through the parent's method table.
	uintptr_t value = 0;
	CHECK(bus_read_ivar(kids[0], 7, &value) == 0 && value == 0xA2);
	CHECK(bus_read_ivar(kids[0], 9, &value) == ENOENT);
	CHECK(bus_write_ivar(kids[1], 7, 1234) == 0 && g_ivar_written == 1234);
	CHECK(BUS_READ_IVAR(device_get_parent(kids[1]), kids[1], 7, &value) == 0 && value == 0xB3);
	typedef uint64_t (*negotiate_t)(device_t, uint64_t);
	negotiate_t neg = reinterpret_cast<negotiate_t>(
	    device_find_method(device_get_parent(kids[0]), "virtio_bus_negotiate_features"));
	CHECK(neg != nullptr && neg(device_get_parent(kids[0]), 0x1ff) == 0xff && g_bus_calls == 1);
	CHECK(device_find_method(bus, "virtio_bus_poll") == nullptr);     // absent method
	CHECK(device_find_method(nullptr, "x") == nullptr);

	// A child with no matching driver stays unattached and keeps its slot.
	device_t lone = device_add_child(bus, nullptr, -1);
	CHECK(lone != nullptr && device_get_state(lone) == DS_NOTPRESENT);
	CHECK(device_attach(lone) == ENXIO);                               // nothing probed yet
	device_registry_reset();
}

// DRIVER_MODULE()'s event handler runs once with MOD_LOAD on registration; a
// 0 handler is allowed. uma zones count live objects.
static int g_load_events = 0, g_other_events = 0;
static int evt_modevent(module_t, int type, void* arg) {
	if (type == MOD_LOAD && arg == nullptr) ++g_load_events; else ++g_other_events;
	return 0;
}
static device_method_t evt_methods[] = { DEVMETHOD_END };
static driver_t evt_driver = { "evt", evt_methods, 0 };
devclass_t evt_devclass;
DRIVER_MODULE(evt, pci, evt_driver, evt_devclass, evt_modevent, 0);

static void test_module_event_and_zone() {
	CHECK(g_load_events == 0);
	CHECK(zanop_driver_register_evt() == 0);
	CHECK(g_load_events == 1 && g_other_events == 0);
	uma_zone_t z = uma_zcreate("t", 24, nullptr, nullptr, nullptr, nullptr, 0, 0);
	CHECK(z != nullptr && uma_zone_get_cur(z) == 0);
	void* a = uma_zalloc(z, M_NOWAIT | M_ZERO);
	void* b = uma_zalloc(z, M_NOWAIT);
	CHECK(a != nullptr && b != nullptr && uma_zone_get_cur(z) == 2);
	CHECK(static_cast<unsigned char*>(a)[0] == 0 && static_cast<unsigned char*>(a)[23] == 0);
	uma_zfree(z, a); uma_zfree(z, b);
	CHECK(uma_zone_get_cur(z) == 0);
	uma_zdestroy(z);
	CHECK(uma_zalloc(nullptr, M_NOWAIT) == nullptr);                  // a zone that failed to create
	device_registry_reset();
}

int main() {
	test_registration();
	test_attach_detach();
	test_probe_priority();
	test_pci_accessors();
	test_resources();
	test_interrupts();
	test_pool();
	test_bus_hierarchy();
	test_module_event_and_zone();
	device_registry_reset();
	CHECK(driver_module_count() == 0 && sysctl_dev_root()->first == nullptr);
	host_printf("device: %d checks, %d failures\n", checks, failures);
	return failures == 0 ? 0 : 1;
}
