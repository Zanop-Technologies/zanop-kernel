#ifndef DRIVERS_RTL8139_HPP
#define DRIVERS_RTL8139_HPP

// Minimal Realtek RTL8139 Ethernet driver (the 8139C-compatible I/O
// register set, no C+ descriptor mode).
//
// The driver drives the RTL8139A/B/C Fast Ethernet controller in its
// classic register set (RTL8139 software programmer's guide):
//   - 32-bit I/O BAR window: MAC reading, reset, RX/TX configuration
//   - RX buffer: one 8K+16 ring buffer, each block is a 4-byte header word
//     (length including CRC in bits 15..0, status in bits 31..16) followed
//     by the frame and its CRC; 4-byte aligned, wrapping at the ring end
//   - TX buffer: four static descriptors selected round-robin, the card
//     appends the FCS
//
// It publishes itself through Net::register_nic() like the native e1000 and
// the FreeBSD-compat drivers, so the IP stack can use any of them.
// The device is a polled driver: poll_receive() drains the RX ring from the
// kernel idle loop, no interrupt handler is wired.

#include "../types.hpp"

namespace Drivers {
namespace RTL8139 {

struct Stats {
    std::uint64_t rx_packets;
    std::uint64_t tx_packets;
    std::uint64_t rx_dropped;
    std::uint64_t tx_dropped;
    bool link_up;
    std::uint8_t  mac[6];
};

void init();
bool is_present();
const Stats& stats();

// Transmit one Ethernet frame (the controller appends the FCS).
bool send_packet(const std::uint8_t* data, std::uint16_t length);

// Poll one received frame out of the RX ring. Returns the copied bytes
// (0 when nothing is queued).
std::uint16_t poll_receive(std::uint8_t* buffer, std::uint16_t buffer_size);

} // namespace RTL8139
} // namespace Drivers

#endif