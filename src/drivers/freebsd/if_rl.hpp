#ifndef DRIVERS_FREEBSD_IF_RL_HPP
#define DRIVERS_FREEBSD_IF_RL_HPP

// FreeBSD if_rl (Realtek 8139) port. Registers the driver with the NIC bus,
// like DRIVER_MODULE(rl, pci, ...) would. Called once from nic_bus_probe().

namespace Net {
void if_rl_register();
}

#endif
