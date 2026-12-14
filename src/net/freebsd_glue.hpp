#ifndef NET_FREEBSD_GLUE_HPP
#define NET_FREEBSD_GLUE_HPP

// Registration bridge for upstream FreeBSD NIC drivers (src/drivers/freebsd/).
//
// The upstream driver objects call DRIVER_MODULE(), which the compat layer
// expands into a `zanop_driver_register_<name>()` registration function.
// freebsd_glue::register_all() runs every one that was linked in, exactly
// once, before nic_bus_probe() walks the PCI bus. See freebsd_glue.cpp.

namespace Net {
namespace freebsd_glue {

// Register every linked-in upstream FreeBSD driver with the NIC bus.
// Returns how many were registered. Safe to call once at boot (Net::init()).
int register_all();

// Publish every ifnet an upstream driver attaches as a Net::Nic (installed
// by register_all()), and bring the bound interfaces up (ifconfig up) once
// nic_bus_probe() has attached the drivers.
void install_ifnet_binding();
void bring_up_bound();

} // namespace freebsd_glue
} // namespace Net

#endif
