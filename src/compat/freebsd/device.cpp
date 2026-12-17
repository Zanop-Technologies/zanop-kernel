// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- FreeBSD network-driver compatibility layer (see
// LICENSES/exempt/BSD-drivers-exception.txt). Original to Zanop; may be
// redistributed under BSD-3-Clause instead of the kernel's AGPL-3.0.

// The newbus device model (see device.hpp): device objects, the driver
// registry and PCI probe/attach, softc, PCI accessors, resources, polled
// interrupts.

#include "device.hpp"
#include "device_glue.hpp"
#include "libkern.hpp"
#include "malloc.hpp"
#include "errno.hpp"

namespace freebsd {

namespace {

constexpr int MAX_DRIVERS = 16;
constexpr int MAX_DEVICES = 64;

struct registered_driver {
    driver_t*   driver;
    devclass_t* devclassp;
    const char* bus;          // parent driver name: "pci", "virtio_pci", ...
};
registered_driver g_drivers[MAX_DRIVERS];
int g_driver_count = 0;

struct devclass g_devclasses[MAX_DRIVERS];
int g_devclass_count = 0;

struct device g_devices[MAX_DEVICES];
int g_next_victim = 0;

struct sysctl_oid_list g_dev_root = { nullptr };

bool same(const char* a, const char* b) {
    while (*a != '\0' && *a == *b) { ++a; ++b; }
    return *a == *b;
}

void copy_str(char* dst, size_t cap, const char* src) {
    size_t i = 0;
    if (src != nullptr) while (src[i] != '\0' && i + 1 < cap) { dst[i] = src[i]; ++i; }
    dst[i] = '\0';
}

typedef int (*method_int_t)(device_t);

void* find_method(driver_t* drv, const char* name) {
    if (drv == nullptr || drv->methods == nullptr) return nullptr;
    for (device_method_t* m = drv->methods; m->name != nullptr; ++m) {
        if (same(m->name, name)) return m->func;
    }
    return nullptr;
}

int call_method(driver_t* drv, device_t dev, const char* name, int missing) {
    void* fn = find_method(drv, name);
    return fn != nullptr ? reinterpret_cast<method_int_t>(fn)(dev) : missing;
}

// A device slot for a location; a free (never claimed) slot is recycled
// round-robin when the pool is full.
device_t device_slot(uint32_t location, bool create) {
    for (int i = 0; i < MAX_DEVICES; ++i) {
        if (g_devices[i].in_use) continue;                   // a child, not a PCI function
        if (g_devices[i].location == location &&
            (g_devices[i].state != DS_NOTPRESENT || g_devices[i].nameunit[0] == 'p')) {
            return &g_devices[i];
        }
    }
    if (!create) return nullptr;
    for (int n = 0; n < MAX_DEVICES; ++n) {
        const int i = (g_next_victim + n) % MAX_DEVICES;
        if (g_devices[i].state == DS_NOTPRESENT && !g_devices[i].in_use) {
            g_next_victim = (i + 1) % MAX_DEVICES;
            __builtin_memset(&g_devices[i], 0, sizeof(g_devices[i]));
            g_devices[i].location = location;
            copy_str(g_devices[i].nameunit, sizeof(g_devices[i].nameunit), "pci");
            g_devices[i].unit = -1;
            return &g_devices[i];
        }
    }
    return nullptr;
}

int lowest_free_unit(devclass_t dc) {
    for (int u = 0; u < 32; ++u) if (!(dc->units_used & (1u << u))) return u;
    return -1;
}

void make_nameunit(device_t dev) {
    snprintf(dev->nameunit, sizeof(dev->nameunit), "%s%d", dev->devclass->name, dev->unit);
}

void release(device_t dev) {
    if (dev->devclass != nullptr && dev->unit >= 0) dev->devclass->units_used &= ~(1u << dev->unit);
    sysctl_ctx_free(&dev->sysctl_ctx);
    if (dev->softc != nullptr && dev->softc_owned) free(dev->softc, nullptr);
    if (dev->in_use) {                       // a child: give the whole slot back
        __builtin_memset(dev, 0, sizeof(*dev));
        dev->unit = -1;
        return;
    }
    const uint32_t location = dev->location;
    __builtin_memset(dev, 0, sizeof(*dev));
    dev->location = location;
    dev->unit = -1;
    copy_str(dev->nameunit, sizeof(dev->nameunit), "pci");
}

} // anonymous namespace

// ---- registry ----------------------------------------------------------------

int driver_module_register(const char* name, driver_t* driver, devclass_t* devclassp) {
    return driver_module_register_on(name, "pci", driver, devclassp);
}

int driver_module_register_on(const char* name, const char* bus, driver_t* driver,
                              devclass_t* devclassp) {
    if (driver == nullptr || devclassp == nullptr || bus == nullptr) return EINVAL;
    if (g_driver_count >= MAX_DRIVERS) return ENOMEM;
    if (*devclassp == nullptr) {
        // One devclass per driver name; a second bus attachment shares it.
        for (int i = 0; i < g_devclass_count; ++i) {
            if (same(g_devclasses[i].name, name)) *devclassp = &g_devclasses[i];
        }
        if (*devclassp == nullptr) {
            if (g_devclass_count >= MAX_DRIVERS) return ENOMEM;
            g_devclasses[g_devclass_count].name = name;
            *devclassp = &g_devclasses[g_devclass_count++];
        }
    }
    g_drivers[g_driver_count].driver = driver;
    g_drivers[g_driver_count].devclassp = devclassp;
    g_drivers[g_driver_count].bus = bus;
    ++g_driver_count;
    return 0;
}

int driver_module_count(void) { return g_driver_count; }

void device_registry_reset(void) {
    for (int i = 0; i < MAX_DEVICES; ++i) {
        if (g_devices[i].softc != nullptr && g_devices[i].softc_owned) free(g_devices[i].softc, nullptr);
    }
    __builtin_memset(g_devices, 0, sizeof(g_devices));
    __builtin_memset(g_drivers, 0, sizeof(g_drivers));
    __builtin_memset(g_devclasses, 0, sizeof(g_devclasses));
    g_driver_count = g_devclass_count = g_next_victim = 0;
    g_dev_root.first = nullptr;
}

device_t make_device_handle(uint8_t bus, uint8_t slot, uint8_t func) {
    const uint32_t location = (static_cast<uint32_t>(bus) << 16) |
                              (static_cast<uint32_t>(slot) << 8) | func;
    return device_slot(location, true);
}

namespace {

// Probe every driver registered on `bus` against `dev` (FreeBSD rules: <= 0
// matches, the value closest to 0 wins). Returns the winning registry index or
// -1; on -1 the device is left without a driver.
int choose_driver(device_t dev, const char* bus) {
    int best = -2000000001;     // below BUS_PROBE_NOWILDCARD
    int best_index = -1;
    for (int i = 0; i < g_driver_count; ++i) {
        if (!same(g_drivers[i].bus, bus)) continue;
        driver_t* drv = g_drivers[i].driver;
        dev->driver = drv;
        dev->devclass = *g_drivers[i].devclassp;
        dev->unit = lowest_free_unit(dev->devclass);
        if (dev->unit < 0) continue;
        make_nameunit(dev);
        const int result = call_method(drv, dev, "device_probe", ENXIO);
        if (result <= 0 && result > best) { best = result; best_index = i; }
    }
    if (best_index < 0) {
        dev->driver = nullptr; dev->devclass = nullptr; dev->unit = -1;
        copy_str(dev->nameunit, sizeof(dev->nameunit), dev->in_use ? "" : "pci");
    }
    return best_index;
}

// Bind the chosen driver: unit, name, softc, sysctl node. State becomes ALIVE.
bool claim_driver(device_t dev, int index) {
    driver_t* drv = g_drivers[index].driver;
    dev->driver = drv;
    dev->devclass = *g_drivers[index].devclassp;
    dev->unit = lowest_free_unit(dev->devclass);
    dev->devclass->units_used |= 1u << dev->unit;
    make_nameunit(dev);
    dev->state = DS_ALIVE;

    if (drv->size != 0) {
        dev->softc = malloc(drv->size, nullptr, M_NOWAIT | M_ZERO);
        if (dev->softc == nullptr) return false;
        __builtin_memset(dev->softc, 0, drv->size);
        dev->softc_owned = true;
    }
    sysctl_ctx_init(&dev->sysctl_ctx);
    dev->sysctl_tree = sysctl_add_oid(&dev->sysctl_ctx, &g_dev_root, OID_AUTO, dev->nameunit,
                                      CTLTYPE_NODE | CTLFLAG_RD, nullptr, 0, nullptr, "N", dev->desc);
    return true;
}

// A child that did not attach goes back to "added, no driver" but keeps its
// slot, so the bus driver's pointer to it stays valid.
void unclaim_child(device_t dev) {
    if (dev->devclass != nullptr && dev->unit >= 0) dev->devclass->units_used &= ~(1u << dev->unit);
    sysctl_ctx_free(&dev->sysctl_ctx);
    if (dev->softc != nullptr && dev->softc_owned) free(dev->softc, nullptr);
    dev->softc = nullptr; dev->softc_owned = false;
    dev->driver = nullptr; dev->devclass = nullptr; dev->unit = -1;
    dev->sysctl_tree = nullptr;
    dev->state = DS_NOTPRESENT;
    dev->nameunit[0] = '\0';
}

} // anonymous namespace

device_t device_probe_and_attach_pci(uint8_t bus, uint8_t slot, uint8_t func) {
    device_t dev = make_device_handle(bus, slot, func);
    if (dev == nullptr) return nullptr;
    if (dev->state == DS_ATTACHED) return dev;

    const int index = choose_driver(dev, "pci");
    if (index < 0) return nullptr;
    if (!claim_driver(dev, index)) { release(dev); return nullptr; }

    const int error = call_method(dev->driver, dev, "device_attach", ENXIO);
    if (error != 0) {
        printf("%s: attach failed (%d)\n", dev->nameunit, error);
        release(dev);
        return nullptr;
    }
    dev->state = DS_ATTACHED;
    printf("%s: <%s> attached\n", dev->nameunit, dev->desc);
    return dev;
}

// ---- bus hierarchy (children of a bus driver) -------------------------------------------

device_t device_add_child(device_t parent, const char* name, int unit) {
    (void)name; (void)unit;     // children are matched by probe, never by name
    if (parent == nullptr) return nullptr;
    for (int n = 0; n < MAX_DEVICES; ++n) {
        const int i = (g_next_victim + n) % MAX_DEVICES;
        if (g_devices[i].state == DS_NOTPRESENT && !g_devices[i].in_use) {
            g_next_victim = (i + 1) % MAX_DEVICES;
            __builtin_memset(&g_devices[i], 0, sizeof(g_devices[i]));
            g_devices[i].in_use = true;
            g_devices[i].parent = parent;
            g_devices[i].unit = -1;
            return &g_devices[i];
        }
    }
    return nullptr;
}

int device_delete_child(device_t parent, device_t child) {
    if (child == nullptr || !child->in_use || child->parent != parent) return EINVAL;
    if (child->state == DS_ATTACHED) {
        const int error = call_method(child->driver, child, "device_detach", 0);
        if (error != 0) return error;
    }
    release(child);                          // frees the whole slot for a child
    return 0;
}

device_t device_get_parent(device_t dev) { return dev ? dev->parent : nullptr; }
void  device_set_ivars(device_t dev, void* ivars) { if (dev) dev->ivars = ivars; }
void* device_get_ivars(device_t dev) { return dev ? dev->ivars : nullptr; }
int   device_get_state(device_t dev) { return dev ? dev->state : DS_NOTPRESENT; }

void* device_find_method(device_t dev, const char* name) {
    return (dev != nullptr) ? find_method(dev->driver, name) : nullptr;
}

int device_probe(device_t dev) {
    if (dev == nullptr || !dev->in_use || dev->parent == nullptr || dev->parent->driver == nullptr)
        return ENXIO;
    if (dev->state != DS_NOTPRESENT) return 0;           // already has a driver
    const int index = choose_driver(dev, dev->parent->driver->name);
    if (index < 0) return ENXIO;
    if (!claim_driver(dev, index)) { unclaim_child(dev); return ENOMEM; }
    return 0;
}

int device_attach(device_t dev) {
    if (dev == nullptr || dev->state != DS_ALIVE) return ENXIO;
    const int error = call_method(dev->driver, dev, "device_attach", ENXIO);
    if (error != 0) {
        printf("%s: attach failed (%d)\n", dev->nameunit, error);
        unclaim_child(dev);
        return error;
    }
    dev->state = DS_ATTACHED;
    printf("%s: <%s> attached\n", dev->nameunit, dev->desc);
    return 0;
}

int device_probe_and_attach(device_t dev) {
    if (dev == nullptr) return ENXIO;
    if (dev->state == DS_ATTACHED) return 0;
    const int error = device_probe(dev);
    return error != 0 ? error : device_attach(dev);
}

int bus_generic_attach(device_t dev) {
    for (int i = 0; i < MAX_DEVICES; ++i) {
        if (g_devices[i].in_use && g_devices[i].parent == dev) (void)device_probe_and_attach(&g_devices[i]);
    }
    return 0;
}

int device_get_children(device_t dev, device_t** list, int* count) {
    static device_t children[MAX_DEVICES];
    int n = 0;
    for (int i = 0; i < MAX_DEVICES; ++i) {
        if (g_devices[i].in_use && g_devices[i].parent == dev) children[n++] = &g_devices[i];
    }
    if (list != nullptr) *list = children;
    if (count != nullptr) *count = n;
    return 0;
}

typedef int (*ivar_read_t)(device_t, device_t, int, uintptr_t*);
typedef int (*ivar_write_t)(device_t, device_t, int, uintptr_t);

int bus_read_ivar(device_t child, int index, uintptr_t* result) {
    if (child == nullptr || child->parent == nullptr) return ENOENT;
    void* fn = find_method(child->parent->driver, "bus_read_ivar");
    return fn != nullptr ? reinterpret_cast<ivar_read_t>(fn)(child->parent, child, index, result) : ENOENT;
}

int bus_write_ivar(device_t child, int index, uintptr_t value) {
    if (child == nullptr || child->parent == nullptr) return ENOENT;
    void* fn = find_method(child->parent->driver, "bus_write_ivar");
    return fn != nullptr ? reinterpret_cast<ivar_write_t>(fn)(child->parent, child, index, value) : ENOENT;
}

int device_delete(device_t dev) {
    if (dev == nullptr || dev->state == DS_NOTPRESENT) return EINVAL;
    int error = 0;
    if (dev->state == DS_ATTACHED) {
        error = call_method(dev->driver, dev, "device_detach", 0);
        if (error != 0) return error;       // driver refused (busy)
    }
    release(dev);
    return 0;
}

// ---- accessors -----------------------------------------------------------------

const char* device_get_name(device_t dev) {
    return (dev != nullptr && dev->driver != nullptr) ? dev->driver->name : nullptr;
}
const char* device_get_nameunit(device_t dev) { return dev ? dev->nameunit : ""; }
int device_get_unit_number(device_t dev) { return dev ? dev->unit : -1; }
uint32_t device_get_unit(device_t dev) { return dev && dev->unit >= 0 ? static_cast<uint32_t>(dev->unit) : 0; }
const char* device_get_desc(device_t dev) { return dev ? dev->desc : nullptr; }
void device_set_desc(device_t dev, const char* desc) { if (dev) copy_str(dev->desc, sizeof(dev->desc), desc); }
void device_set_desc_copy(device_t dev, const char* desc) { device_set_desc(dev, desc); }
int device_is_attached(device_t dev) { return dev != nullptr && dev->state == DS_ATTACHED; }
struct sysctl_ctx_list* device_get_sysctl_ctx(device_t dev) { return dev ? &dev->sysctl_ctx : nullptr; }
struct sysctl_oid* device_get_sysctl_tree(device_t dev) { return dev ? dev->sysctl_tree : nullptr; }
struct sysctl_oid_list* sysctl_dev_root(void) { return &g_dev_root; }

void* device_get_softc(device_t dev) { return dev ? dev->softc : nullptr; }
void device_set_softc(device_t dev, void* sc) {
    if (dev == nullptr) return;
    if (dev->softc != nullptr && dev->softc_owned) free(dev->softc, nullptr);
    dev->softc = sc;
    dev->softc_owned = false;
}

int device_printf(device_t dev, const char* fmt, ...) {
    char text[256];
    __builtin_va_list ap;
    __builtin_va_start(ap, fmt);
    const int n = vsnprintf(text, sizeof(text), fmt, ap);
    __builtin_va_end(ap);
    printf("%s: %s", dev ? dev->nameunit : "?", text);
    return n;
}

int bus_generic_detach(device_t dev) {
    for (int i = 0; i < MAX_DEVICES; ++i) {
        if (g_devices[i].in_use && g_devices[i].parent == dev && g_devices[i].state != DS_NOTPRESENT) {
            const int error = device_delete_child(dev, &g_devices[i]);
            if (error != 0) return error;
        }
    }
    return 0;
}
int bus_generic_suspend(device_t) { return 0; }
int bus_generic_resume(device_t) { return 0; }
int bus_generic_shutdown(device_t) { return 0; }

// ---- PCI -------------------------------------------------------------------------

uint16_t pci_get_vendor(device_t dev)    { return static_cast<uint16_t>(pci_read_config(dev, PCIR_VENDOR, 2)); }
uint16_t pci_get_device(device_t dev)    { return static_cast<uint16_t>(pci_read_config(dev, PCIR_DEVICE, 2)); }
uint16_t pci_get_subvendor(device_t dev) { return static_cast<uint16_t>(pci_read_config(dev, PCIR_SUBVEND_0, 2)); }
uint16_t pci_get_subdevice(device_t dev) { return static_cast<uint16_t>(pci_read_config(dev, PCIR_SUBDEV_0, 2)); }
uint8_t  pci_get_revid(device_t dev)     { return static_cast<uint8_t>(pci_read_config(dev, PCIR_REVID, 1)); }
uint8_t  pci_get_class(device_t dev)     { return static_cast<uint8_t>(pci_read_config(dev, PCIR_CLASS, 1)); }
uint8_t  pci_get_subclass(device_t dev)  { return static_cast<uint8_t>(pci_read_config(dev, PCIR_SUBCLASS, 1)); }
uint32_t pci_get_devid(device_t dev)     { return pci_read_config(dev, PCIR_VENDOR, 4); }
uint8_t  pci_get_bus(device_t dev)       { return static_cast<uint8_t>(dev->location >> 16); }
uint8_t  pci_get_slot(device_t dev)      { return static_cast<uint8_t>(dev->location >> 8); }
uint8_t  pci_get_function(device_t dev)  { return static_cast<uint8_t>(dev->location); }

namespace {
int set_command_bits(device_t dev, uint32_t set, uint32_t clear) {
    const uint32_t cmd = pci_read_config(dev, PCIR_COMMAND, 2);
    pci_write_config(dev, PCIR_COMMAND, (cmd & ~clear) | set, 2);
    return 0;
}
} // anonymous namespace

int pci_enable_busmaster(device_t dev)  { return set_command_bits(dev, PCIM_CMD_BUSMASTEREN, 0); }
int pci_disable_busmaster(device_t dev) { return set_command_bits(dev, 0, PCIM_CMD_BUSMASTEREN); }
int pci_enable_io(device_t dev, int space) {
    return set_command_bits(dev, space == SYS_RES_IOPORT ? PCIM_CMD_PORTEN : PCIM_CMD_MEMEN, 0);
}

// No MSI / MSI-X: report none, refuse allocation, and the driver uses INTx.
int pci_msi_count(device_t)  { return 0; }
int pci_msix_count(device_t) { return 0; }
int pci_alloc_msi(device_t, int*)  { return ENODEV; }
int pci_alloc_msix(device_t, int*) { return ENODEV; }
int pci_release_msi(device_t) { return 0; }

// ---- resources ---------------------------------------------------------------------

struct resource* bus_alloc_resource(device_t dev, int type, int* rid,
                                    uint64_t start, uint64_t, uint64_t count, unsigned int) {
    if (dev == nullptr || rid == nullptr) return nullptr;
    auto* r = static_cast<struct resource*>(malloc(sizeof(struct resource), nullptr, M_NOWAIT));
    if (r == nullptr) return nullptr;
    __builtin_memset(r, 0, sizeof(*r));
    r->name = dev->nameunit;
    r->type = type;
    r->rid = *rid;
    r->start = start;
    r->size = count;

    if (type == SYS_RES_MEMORY || type == SYS_RES_IOPORT) {
        // The rid is the BAR's configuration offset (PCIR_BAR(n)).
        if (*rid < PCIR_BAR(0) || *rid > PCIR_BAR(5)) { free(r, nullptr); return nullptr; }
        const int bar = (*rid - PCIR_BAR(0)) / 4;
        const uint32_t raw = pci_read_config(dev, *rid, 4);
        const bool io = (raw & PCIM_BAR_IO_SPACE) != 0;
        if (io != (type == SYS_RES_IOPORT)) { free(r, nullptr); return nullptr; }
        if (io) {
            r->start = raw & PCIM_BAR_IO_BASE;
        } else {
            r->mmio = reinterpret_cast<void*>(pci_map_bar(dev, bar));
            if (r->mmio == nullptr) { free(r, nullptr); return nullptr; }
            r->start = reinterpret_cast<uint64_t>(r->mmio);
        }
    } else if (type == SYS_RES_IRQ) {
        // Only the legacy INTx line (rid 0) exists.
        if (*rid != 0) { free(r, nullptr); return nullptr; }
        r->start = pci_read_config(dev, PCIR_INTLINE, 1);
        r->size = 1;
    } else {
        free(r, nullptr);
        return nullptr;
    }
    return r;
}

struct resource* bus_alloc_resource_any(device_t dev, int type, int* rid, unsigned int flags) {
    return bus_alloc_resource(dev, type, rid, 0, ~0ull, 1, flags);
}

int bus_release_resource(device_t, int, int, struct resource* r) {
    if (r != nullptr) free(r, nullptr);
    return 0;
}
int bus_deactivate_resource(device_t, int, int, struct resource*) { return 0; }
int bus_activate_resource(device_t, int, int, struct resource*) { return 0; }

bus_space_tag_t rman_get_bustag(struct resource* r) { return r && r->type == SYS_RES_IOPORT ? BUS_SPACE_PORT_TAG : 0; }
bus_space_handle_t rman_get_bushandle(struct resource* r) {
    if (r == nullptr) return 0;
    return r->type == SYS_RES_IOPORT ? r->start : reinterpret_cast<uint64_t>(r->mmio);
}
uint64_t rman_get_start(struct resource* r) { return r ? r->start : 0; }
uint64_t rman_get_end(struct resource* r)   { return r ? r->start + (r->size ? r->size - 1 : 0) : 0; }
uint64_t rman_get_size(struct resource* r)  { return r ? r->size : 0; }
int      rman_get_rid(struct resource* r)   { return r ? r->rid : -1; }
void*    rman_get_virtual(struct resource* r) { return r ? r->mmio : nullptr; }

int resource_disabled(const char*, int) { return 0; }

struct cdev* led_create(led_t, void*, const char*) { return nullptr; }
void led_destroy(struct cdev*) {}

// ---- interrupts (polled) -------------------------------------------------------------

namespace {
struct intr_entry {
    driver_filter_t filter;
    driver_intr_t   intr;
    void*           arg;
    bool            used;
};
intr_entry g_intrs[16];
} // anonymous namespace

int bus_setup_intr(device_t, struct resource* r, int, driver_filter_t filter,
                   driver_intr_t intr, void* arg, void** cookiep) {
    if (r == nullptr || r->type != SYS_RES_IRQ || (filter == nullptr && intr == nullptr)) return EINVAL;
    for (int i = 0; i < 16; ++i) {
        if (g_intrs[i].used) continue;
        g_intrs[i].used = true;
        g_intrs[i].filter = filter;
        g_intrs[i].intr = intr;
        g_intrs[i].arg = arg;
        if (cookiep != nullptr) *cookiep = &g_intrs[i];
        return 0;
    }
    return ENOMEM;
}

int bus_teardown_intr(device_t, struct resource*, void* cookie) {
    for (int i = 0; i < 16; ++i) {
        if (&g_intrs[i] == cookie) { g_intrs[i].used = false; return 0; }
    }
    return EINVAL;
}

int bus_describe_intr(device_t, struct resource*, void*, const char*, ...) { return 0; }
int bus_bind_intr(device_t, struct resource*, int) { return 0; }

// Called from the network poll loop before the taskqueues run: stands in for
// the interrupt line.
void intr_poll(void) {
    for (int i = 0; i < 16; ++i) {
        if (!g_intrs[i].used) continue;
        if (g_intrs[i].filter != nullptr) {
            const int r = g_intrs[i].filter(g_intrs[i].arg);
            if (r != FILTER_SCHEDULE_THREAD || g_intrs[i].intr == nullptr) continue;
        }
        if (g_intrs[i].intr != nullptr) g_intrs[i].intr(g_intrs[i].arg);
    }
}

} // namespace freebsd
