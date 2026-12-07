#ifndef NET_NIC_HPP
#define NET_NIC_HPP

// Network interface abstraction for the Zanop stack.
//
// Before this layer the IPv4/ARP/DHCP code called Drivers::E1000 directly,
// so only that one controller could ever carry traffic. Every network driver
// -- native or FreeBSD-source-compatible (see src/compat/freebsd) -- now
// registers a Nic here, and the stack only ever talks to this registry.
//
// A driver fills a Nic and calls register_nic(). The Nic owns flat
// packet-buffer entry points (the stack's view of the world), while the
// FreeBSD compat layer adapts the same device to ifnet/mbuf for drivers
// written against FreeBSD source.

#include "../types.hpp"

namespace Net {

constexpr size_t MAX_NICS = 8;
constexpr size_t NIC_NAME_MAX = 16;

// Static description of one network interface. Function pointers are the
// minimal driver contract: transmit an Ethernet frame, poll one received
// Ethernet frame, and report link/MAC/statistics.
struct Nic {
    const char* name;            // e.g. "em0", "e1000e0"
    const char* driver;          // e.g. "e1000", "if_em" (FreeBSD port)
    uint8_t     mac[6];
    bool        (*present)(void);                      // driver attached and ready
    bool        (*send)(const uint8_t* frame, uint16_t len);
    uint16_t    (*poll_recv)(uint8_t* buffer, uint16_t len); // 0 = no packet
    bool        (*link_up)(void);
    void        (*get_stats)(uint64_t& rx, uint64_t& tx, uint64_t& rx_drop,
                             uint64_t& tx_drop);
    uint16_t    mtu;
    uint64_t    baudrate;
};

// Register a driver-provided interface. Returns the assigned index or -1.
// The NIC becomes "up" only once link_up() reports carrier.
int  register_nic(const Nic& nic);

// Number of registered interfaces (runtime registry entries only).
size_t nic_count();

// The interface that currently carries traffic, or nullptr. This is the
// single NIC that has carrier and is marked active.
Nic* primary_nic();

// Look up by name ("em0", "e1000e0", ...) or index; nullptr/-1 when unknown.
Nic* nic_by_name(const char* name);
Nic* nic_by_index(size_t index);

// -- stack-facing entry points (used by net.cpp, arp.cpp, dhcp.cpp) --------

bool     nic_present();
const char* nic_name();
const char* nic_driver();
const uint8_t* nic_mac();

bool     nic_send(const uint8_t* frame, uint16_t len);
uint16_t nic_poll(uint8_t* buffer, uint16_t len);

bool     nic_link_up();
void     nic_stats(uint64_t& rx, uint64_t& tx, uint64_t& rx_drop,
                   uint64_t& tx_drop);

// Driver-side receive path for FreeBSD-compatible drivers: the driver glue
// (if_input) copies a received frame here, and the stack's poll() drains it
// on the next pass.
//
// `nic` may be null to target the primary interface. Returns false when the
// interface has no pending receive buffer capacity.
bool nic_receive(Nic* nic, const uint8_t* frame, uint16_t len);

// Drain one frame queued by nic_receive() into `buffer` (same semantics as
// nic_poll()). Kept separate so the FreeBSD driver's rx path, which runs
// from an interrupt/task, never calls straight into the IP stack: the frame
// crosses a small per-NIC queue and is handled at poll time.
uint16_t nic_dequeue(Nic* nic, uint8_t* buffer, uint16_t buffer_size);

// Initialize the registry (no-op today; called from Net::init()).
void nic_init();

} // namespace Net

#endif
