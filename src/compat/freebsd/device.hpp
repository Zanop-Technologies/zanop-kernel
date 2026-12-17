// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- FreeBSD network-driver compatibility layer (see
// LICENSES/exempt/BSD-drivers-exception.txt). Original to Zanop; may be
// redistributed under BSD-3-Clause instead of the kernel's AGPL-3.0.

#ifndef COMPAT_FREEBSD_DEVICE_HPP
#define COMPAT_FREEBSD_DEVICE_HPP

// The newbus device model a FreeBSD PCI driver expects: device_t objects with
// a name and unit ("em0"), a softc allocated for the driver, a description, a
// sysctl subtree, the DRIVER_MODULE/DEVMETHOD registration idioms, PCI
// configuration accessors and bus resource/interrupt allocation.
//
// How a driver gets attached:
//   1. the driver's DRIVER_MODULE() defines zanop_driver_register_<name>(),
//      which the glue calls once (the kernel runs no static constructors);
//   2. the PCI scan calls device_probe_and_attach_pci(bus, slot, func);
//   3. every registered driver's device_probe is run on a candidate device
//      (FreeBSD rules: <= 0 matches, the value closest to 0 wins), then the
//      winner's device_attach, with a zeroed softc of the driver's size.
// Interrupts are polled (intr_poll, from the network poll loop); there is no
// MSI or MSI-X, so drivers fall back to legacy INTx handling.

#include "types.hpp"
#include "bus.hpp"
#include "sysctl.hpp"
#include "pcireg.hpp"
#include "module.hpp"      // make_device_handle, legacy driver_entry registry

// ---- kobj-style driver description -----------------------------------------
struct kobj_method {
    const char* name;      // "device_probe", "device_attach", ...
    void*       func;
};
typedef struct kobj_method device_method_t;

struct kobj_class {
    const char*       name;       // "em"
    device_method_t*  methods;    // terminated by DEVMETHOD_END
    size_t            size;       // sizeof(softc)
};
typedef struct kobj_class driver_t;

struct devclass {
    const char* name;
    uint32_t    units_used;       // bit n set: unit n is taken
};
typedef struct devclass* devclass_t;

#define DEVMETHOD(name, func) { #name, reinterpret_cast<void*>(func) }
#define DEVMETHOD_END { nullptr, nullptr }

// Device states.
#define DS_NOTPRESENT 0
#define DS_ALIVE      1       // probed, driver chosen
#define DS_ATTACHED   2

struct device {
    uint32_t         location;       // (bus << 16) | (slot << 8) | func
    int              unit;
    int              state;
    driver_t*        driver;
    devclass_t       devclass;
    void*            softc;
    bool             softc_owned;
    char             nameunit[16];   // "em0"
    char             desc[80];
    device_t         parent;         // bus the device hangs off (nullptr for PCI)
    void*            ivars;          // bus-private data (device_set_ivars)
    bool             in_use;         // child slot claimed by device_add_child
    struct sysctl_ctx_list sysctl_ctx;
    struct sysctl_oid*     sysctl_tree;
};

// Probe results (<sys/bus.h>).
#define BUS_PROBE_SPECIFIC     0
#define BUS_PROBE_VENDOR       (-10)
#define BUS_PROBE_DEFAULT      (-20)
#define BUS_PROBE_LOW_PRIORITY (-40)
#define BUS_PROBE_GENERIC      (-100)
#define BUS_PROBE_HOOVER       (-1000000)
#define BUS_PROBE_NOWILDCARD   (-2000000000)

// DRIVER_MODULE(name, bus, driver, devclass, evh, arg): the registration
// function the glue calls. `bus`, `evh` and `arg` have no meaning here.
// `bus` names the parent driver: "pci" for a PCI function, or e.g. "virtio_pci"
// for a child device a bus driver added with device_add_child().
#define DRIVER_MODULE(name, bus, driver, devclass, evh, arg) \
    ZANOP_DRIVER_MODULE_REAL(name, bus, driver, devclass, evh, arg)
#define ZANOP_DRIVER_MODULE_REAL(name, bus, driver, devclass, evh, arg) \
    int zanop_driver_register_##name(void); \
    int zanop_driver_register_##name(void) { \
        zanop_module_load(evh, (void*)(arg)); \
        return freebsd::driver_module_register_on(#name, #bus, &(driver), &(devclass)); \
    }
#define MODULE_DEPEND(mod, dep, vmin, vpref, vmax) \
    struct zanop_module_dependency_##mod##_##dep
#define MODULE_VERSION(mod, version) \
    struct zanop_module_version_##mod

namespace freebsd {

// ---- registry and bus scan ---------------------------------------------------
int driver_module_register(const char* name, driver_t* driver, devclass_t* devclassp);
// Same, for a driver that attaches to a bus other than PCI: `bus` is the
// parent driver's name.
int driver_module_register_on(const char* name, const char* bus, driver_t* driver,
                              devclass_t* devclassp);
int driver_module_count(void);

// Create (or find) the device at a PCI location, run probe on the registered
// drivers and attach the best one. Returns the attached device, or nullptr
// when no driver claimed it or attach failed.
device_t device_probe_and_attach_pci(uint8_t bus, uint8_t slot, uint8_t func);
// Detach and delete (calls device_detach, frees the softc, frees the unit).
int device_delete(device_t dev);
// Forget all devices and drivers (host tests).
void device_registry_reset(void);

// ---- bus hierarchy -----------------------------------------------------------
// A bus driver (virtio_pci) creates child devices with device_add_child() and
// attaches them with bus_generic_attach(); a child driver registered with
// DRIVER_MODULE(name, <bus driver name>, ...) probes against them. The parent
// answers the child's questions through its own method table (BUS_READ_IVAR,
// VIRTIO_BUS_*), found by name with device_find_method().
device_t    device_add_child(device_t parent, const char* name, int unit);
int         device_delete_child(device_t parent, device_t child);
device_t    device_get_parent(device_t dev);
void        device_set_ivars(device_t dev, void* ivars);
void*       device_get_ivars(device_t dev);
int         device_get_state(device_t dev);
int         device_probe(device_t dev);              // pick a driver; <= 0 on a match
int         device_attach(device_t dev);             // attach the driver probe picked
int         device_probe_and_attach(device_t dev);
int         bus_generic_attach(device_t dev);        // probe and attach every child
int         device_get_children(device_t dev, device_t** list, int* count);
// The function registered under `name` in the device's driver, or nullptr.
void*       device_find_method(device_t dev, const char* name);
int         bus_read_ivar(device_t dev, int index, uintptr_t* result);   // child -> parent
int         bus_write_ivar(device_t dev, int index, uintptr_t value);
#define BUS_READ_IVAR(parent, child, index, result)  freebsd::bus_read_ivar((child), (index), (result))
#define BUS_WRITE_IVAR(parent, child, index, value)  freebsd::bus_write_ivar((child), (index), (value))

// ---- device accessors ---------------------------------------------------------
const char* device_get_name(device_t dev);
const char* device_get_nameunit(device_t dev);
int         device_get_unit_number(device_t dev);   // int-typed; see device_get_unit
const char* device_get_desc(device_t dev);
void        device_set_desc(device_t dev, const char* desc);
void        device_set_desc_copy(device_t dev, const char* desc);
int         device_is_attached(device_t dev);
struct sysctl_ctx_list* device_get_sysctl_ctx(device_t dev);
struct sysctl_oid*      device_get_sysctl_tree(device_t dev);
// The "dev" sysctl root: one node per attached device.
struct sysctl_oid_list* sysctl_dev_root(void);

// Plain bus_generic_* behaviour for a leaf driver.
int bus_generic_detach(device_t dev);
int bus_generic_suspend(device_t dev);
int bus_generic_resume(device_t dev);
int bus_generic_shutdown(device_t dev);

// ---- PCI accessors -------------------------------------------------------------
uint16_t pci_get_vendor(device_t dev);
uint16_t pci_get_device(device_t dev);
uint16_t pci_get_subvendor(device_t dev);
uint16_t pci_get_subdevice(device_t dev);
uint8_t  pci_get_revid(device_t dev);
uint8_t  pci_get_class(device_t dev);
uint8_t  pci_get_subclass(device_t dev);
uint32_t pci_get_devid(device_t dev);
uint8_t  pci_get_bus(device_t dev);
uint8_t  pci_get_slot(device_t dev);
uint8_t  pci_get_function(device_t dev);
int      pci_enable_busmaster(device_t dev);
int      pci_disable_busmaster(device_t dev);
int      pci_enable_io(device_t dev, int space);
int      pci_msi_count(device_t dev);
int      pci_msix_count(device_t dev);
int      pci_alloc_msi(device_t dev, int* count);
int      pci_alloc_msix(device_t dev, int* count);
int      pci_release_msi(device_t dev);

// ---- resources and interrupts ---------------------------------------------------
struct resource* bus_alloc_resource_any(device_t dev, int type, int* rid, unsigned int flags);
int bus_describe_intr(device_t dev, struct resource* irq, void* cookie, const char* fmt, ...);
int bus_bind_intr(device_t dev, struct resource* irq, int cpu);
int bus_activate_resource(device_t dev, int type, int rid, struct resource* r);

bus_space_tag_t    rman_get_bustag(struct resource* r);
bus_space_handle_t rman_get_bushandle(struct resource* r);
uint64_t           rman_get_start(struct resource* r);
uint64_t           rman_get_end(struct resource* r);
uint64_t           rman_get_size(struct resource* r);
int                rman_get_rid(struct resource* r);
void*              rman_get_virtual(struct resource* r);

// Hints (device.hints): none are set.
int resource_disabled(const char* name, int unit);

// LED(4): no LEDs to drive.
struct cdev;
typedef void (*led_t)(void* priv, int onoff);
struct cdev* led_create(led_t func, void* priv, const char* name);
void led_destroy(struct cdev* dev);

} // namespace freebsd

using freebsd::device_get_name;
using freebsd::device_get_nameunit;
using freebsd::device_get_desc;
using freebsd::device_set_desc;
using freebsd::device_set_desc_copy;
using freebsd::device_is_attached;
using freebsd::device_get_sysctl_ctx;
using freebsd::device_get_sysctl_tree;
using freebsd::bus_generic_detach;
using freebsd::bus_generic_attach;
using freebsd::device_add_child;
using freebsd::device_delete_child;
using freebsd::device_get_parent;
using freebsd::device_set_ivars;
using freebsd::device_get_ivars;
using freebsd::device_get_state;
using freebsd::device_probe;
using freebsd::device_attach;
using freebsd::device_probe_and_attach;
using freebsd::device_get_children;
using freebsd::device_find_method;
using freebsd::bus_generic_suspend;
using freebsd::bus_generic_resume;
using freebsd::bus_generic_shutdown;
using freebsd::pci_get_vendor;
using freebsd::pci_get_device;
using freebsd::pci_get_subvendor;
using freebsd::pci_get_subdevice;
using freebsd::pci_get_revid;
using freebsd::pci_get_class;
using freebsd::pci_get_subclass;
using freebsd::pci_get_devid;
using freebsd::pci_get_bus;
using freebsd::pci_get_slot;
using freebsd::pci_get_function;
using freebsd::pci_enable_busmaster;
using freebsd::pci_disable_busmaster;
using freebsd::pci_enable_io;
using freebsd::pci_msi_count;
using freebsd::pci_msix_count;
using freebsd::pci_alloc_msi;
using freebsd::pci_alloc_msix;
using freebsd::pci_release_msi;
using freebsd::bus_alloc_resource_any;
using freebsd::bus_describe_intr;
using freebsd::bus_bind_intr;
using freebsd::bus_activate_resource;
// bus_read_N / bus_write_N: register access through a resource.
#define bus_read_1(r, off)      bus_space_read_1(rman_get_bustag(r), rman_get_bushandle(r), (off))
#define bus_read_2(r, off)      bus_space_read_2(rman_get_bustag(r), rman_get_bushandle(r), (off))
#define bus_read_4(r, off)      bus_space_read_4(rman_get_bustag(r), rman_get_bushandle(r), (off))
#define bus_write_1(r, off, v)  bus_space_write_1(rman_get_bustag(r), rman_get_bushandle(r), (off), (v))
#define bus_write_2(r, off, v)  bus_space_write_2(rman_get_bustag(r), rman_get_bushandle(r), (off), (v))
#define bus_write_4(r, off, v)  bus_space_write_4(rman_get_bustag(r), rman_get_bushandle(r), (off), (v))

using freebsd::rman_get_bustag;
using freebsd::rman_get_bushandle;
using freebsd::rman_get_start;
using freebsd::rman_get_end;
using freebsd::rman_get_size;
using freebsd::rman_get_rid;
using freebsd::rman_get_virtual;
using freebsd::resource_disabled;
using freebsd::led_create;
using freebsd::led_destroy;

#endif
