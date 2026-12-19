#ifndef NET_NIC_BUS_HPP
#define NET_NIC_BUS_HPP

// PCI bus enumeration for FreeBSD-style network drivers.
//
// On FreeBSD the PCI bus probes every driver registered with DRIVER_MODULE()
// against every device it enumerates, then calls the matching driver's
// attach(). This is the Zanop equivalent: each FreeBSD-compatible driver
// registers a `driver_entry` (probe/attach callbacks + PCI id table) via
// freebsd::driver_register(), and nic_bus_probe() walks the PCI buses calling
// probe() then attach() for each registered driver.
//
// Native drivers (src/drivers/*) register a Nic directly instead and do not
// participate here.

namespace Net {

// Scan all PCI buses/functions and attach the first registered driver that
// claims each device. Safe to call once at boot; returns devices attached.
int nic_bus_probe();

} // namespace Net

#endif
