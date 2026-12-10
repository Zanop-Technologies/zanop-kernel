// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- FreeBSD network-driver compatibility layer (see
// LICENSES/exempt/BSD-drivers-exception.txt). Original to Zanop; may be
// redistributed under BSD-3-Clause instead of the kernel's AGPL-3.0.

#ifndef COMPAT_FREEBSD_DEVICESFACE_HPP
#define COMPAT_FREEBSD_DEVICESFACE_HPP

// Newbus device surface: device_printf/device_get_softc/bus_setup_intr and
// friends, added so *unmodified* FreeBSD driver sources (src/drivers/freebsd/)
// compile directly against the compat layer. Nothing existing changes: these
// are additive declarations; compat.cpp provides the runtime.

#include "types.hpp"
#include "bus.hpp"
#include "sysctl.hpp"

// Driver softc slot: FreeBSD stores a per-device opaque softc via
// device_set_softc()/device_get_softc(). Zanop keeps a fixed slot per
// device_t handle (device_t encodes bus/slot/func, so the slot index is
// the PCI slot).
namespace freebsd {

constexpr int DEVICE_SOFTC_MAX = 32;
constexpr size_t DEVICE_SOFTC_SIZE = 8192; // covers the largest driver softc

void*  device_get_softc(device_t dev);
void   device_set_softc(device_t dev, void* sc);
uint32_t device_get_unit(device_t dev);

// device_printf(device, fmt, ...): "em0: ..." style log to serial.
int device_printf(device_t dev, const char* fmt, ...)
    __attribute__((format(printf, 2, 3)));

// Resource allocation API. Zanop identity-maps BARs, so bus_alloc_resource()
// returns the identity-mapped MMIO base directly and bus_release_resource()
// is a no-op.
struct resource* bus_alloc_resource(device_t dev, int type, int* rid,
                                    uint64_t start, uint64_t end,
                                    uint64_t count, unsigned int flags);
int bus_release_resource(device_t dev, int type, int rid, struct resource* r);
int bus_deactivate_resource(device_t dev, int type, int rid, struct resource* r);

// bus_setup_intr(): registers the handler into a table polled from
// Net::periodic() (there is no per-vector IRQ wiring for compat drivers --
// see docs/compat/freebsd_net.md "What is intentionally not implemented").
typedef int (*driver_filter_t_fb)(void*);
typedef int (*driver_intr_t_fb)(void*);
int bus_setup_intr(device_t dev, struct resource* r, int flags,
                   driver_filter_t filter, driver_intr_t intr, void* arg,
                   void** cookiep);
int bus_teardown_intr(device_t dev, struct resource* r, void* cookie);

// RF_* resource flags referenced by the drivers.
constexpr unsigned int RF_ACTIVE = 0x1;
constexpr unsigned int RF_SHAREABLE = 0x4;

// device_t QUIESCE flag / probe return spellings.
constexpr int BUS_PROBE_DEFAULT = 0;

} // namespace freebsd

using freebsd::device_get_softc;
using freebsd::device_set_softc;
using freebsd::device_get_unit;
using freebsd::device_printf;
using freebsd::bus_alloc_resource;
using freebsd::bus_release_resource;
using freebsd::bus_deactivate_resource;
using freebsd::bus_setup_intr;
using freebsd::bus_teardown_intr;
using freebsd::RF_ACTIVE;
using freebsd::RF_SHAREABLE;

// INTR_* names the Intel drivers pass.
#define INTR_MPSAFE_FB 0x0004

#endif
