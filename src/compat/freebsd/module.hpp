// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- FreeBSD network-driver compatibility layer (see
// LICENSES/exempt/BSD-drivers-exception.txt). Original to Zanop; may be
// redistributed under BSD-3-Clause instead of the kernel's AGPL-3.0.

#ifndef COMPAT_FREEBSD_MODULE_HPP
#define COMPAT_FREEBSD_MODULE_HPP

// <sys/module.h> -- the driver registration surface.
//
// FreeBSD declares a network driver with
//
//   DRIVER_MODULE(em, pci, em_driver, em_devclass, 0, 0);
//   MODULE_PNP_INFO("U16:vendor;U16:device", pci, em_driver, em_pci_tbl,
//                   nitems(em_pci_tbl) - 1);
//
// and the PCI bus calls em_driver's probe()/attach() for each matching
// device. Zanop has no module loader, so the NIC bus has a static driver
// registry instead: each driver registers its PCI probe/attach callbacks
// once, and the bus (src/net/nic.cpp) walks them in registration order at
// boot, callng probe() then attach() on the device that matched.

#include "types.hpp"
#include "bus.hpp"

namespace freebsd {

struct pci_id { uint16_t vendor; uint16_t device; uint16_t subvendor; uint16_t subdevice; uint32_t class_mask; };

// A driver's PCI identity table and callbacks.
struct driver_entry {
    const char* name;             // "em", "igb", ...
    const char* module;           // "if_em", "if_igb"
    const struct pci_id* ids;     // PCI id table
    int nids;
    int (*probe)(device_t dev);   // returns 0 if this driver handles the device
    int (*attach)(device_t dev);  // returns 0 on success
    int (*detach)(device_t dev);  // optional
};

// Called by each driver once, like DRIVER_MODULE() would do.
// Provided by src/net/nic_bus.cpp.
int driver_register(const struct driver_entry* entry);

// Encode a PCI device into the device_t handle used by the driver callback.
// `dev` is (bus << 16) | (slot << 8) | func.
device_t make_device_handle(uint8_t bus, uint8_t slot, uint8_t func);

// Bus enumeration support (used by src/net/nic_bus.cpp).
const struct driver_entry* driver_by_index(int index);
int driver_total(void);

} // namespace freebsd

using freebsd::driver_entry;

// MODULE_PNP_INFO: record the id table. The bus registry does this from
// driver_register(), so the macro only needs to reference the table.
// Module event handlers (DECLARE_MODULE): there is no module loader, so the
// declaration only has to type-check; the handler is never called.
struct module;
typedef struct module* module_t;
typedef int (*modeventhand_t)(module_t, int, void*);
typedef struct moduledata {
    const char*    name;
    modeventhand_t evhand;
    void*          priv;
} moduledata_t;
enum modeventtype { MOD_LOAD, MOD_UNLOAD, MOD_SHUTDOWN, MOD_QUIESCE };
#define SI_SUB_DRIVERS 0
#define SI_ORDER_FIRST 0
#define DECLARE_MODULE(name, data, sub, order) struct zanop_declare_module_##name

// DRIVER_MODULE(..., evh, arg): the module event handler is called once with
// MOD_LOAD when the driver registers, as the kernel linker would do at boot
// (drivers create their zones and global state there). `evh` is 0 for most
// drivers, hence the overload on int.
inline void zanop_module_load(int, void*) {}
inline void zanop_module_load(modeventhand_t evh, void* arg) {
    if (evh != nullptr) (void)evh(nullptr, MOD_LOAD, arg);
}

#define MODULE_PNP_INFO(desc, bus, driver, table, num) \
    ((void)(desc), (void)(driver), (void)(table), (void)(num))

#endif
