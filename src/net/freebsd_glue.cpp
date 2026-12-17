// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- glue between upstream FreeBSD NIC driver objects and the
// Zanop NIC bus (src/net/nic_bus.cpp).
//
// The upstream driver sources live unmodified in src/drivers/freebsd/ and
// are compiled separately (see the Makefile `freebsd-drivers` target). Each
// of them calls DRIVER_MODULE(name, pci, driver, devclass, 0, 0), which the
// compat layer's macro turns into a static descriptor plus a one-time
// registration function `zanop_driver_register_<name>()`.
//
// This translation unit does the ONLY Zanop-specific thing a FreeBSD driver
// needs: run those registration functions once at boot so the driver's
// probe/attach callbacks land in the same registry nic_bus_probe() walks.
// It is intentionally the *only* Zanop-side file that knows the driver
// names, so adding a new upstream driver means one line here plus one
// Makefile line -- no edits to upstream sources or the compat layer.

#include "freebsd_glue.hpp"
#include "../compat/freebsd/module.hpp"
#include "../drivers/serial.hpp"

// Defined at global scope by the DRIVER_MODULE() expansion inside each
// upstream driver translation unit (weak: absent when that driver is not
// linked in, and the glue then skips it).
__attribute__((weak)) int zanop_driver_register_em(void);
__attribute__((weak)) int zanop_driver_register_igb(void);
__attribute__((weak)) int zanop_driver_register_lem(void);
__attribute__((weak)) int zanop_driver_register_virtio_pci(void);
__attribute__((weak)) int zanop_driver_register_vtnet(void);

namespace Net {

namespace freebsd_glue {

// Declared by DRIVER_MODULE() expansions inside the upstream driver
// translation units (weak: a driver that is not linked in contributes no
// symbol, and the glue skips it).

int register_all() {
    install_ifnet_binding();
    int registered = 0;
    if (zanop_driver_register_em != nullptr && zanop_driver_register_em() == 0) ++registered;
    if (zanop_driver_register_igb != nullptr && zanop_driver_register_igb() == 0) ++registered;
    if (zanop_driver_register_lem != nullptr && zanop_driver_register_lem() == 0) ++registered;
    if (zanop_driver_register_virtio_pci != nullptr && zanop_driver_register_virtio_pci() == 0) ++registered;
    if (zanop_driver_register_vtnet != nullptr && zanop_driver_register_vtnet() == 0) ++registered;
    if (registered != 0) {
        serial::write_string("freebsd_glue: ");
        serial::write(static_cast<char>('0' + registered));
        serial::write_string(" upstream driver(s) registered with the NIC bus\n");
    }
    return registered;
}

} // namespace freebsd_glue

} // namespace Net
