#ifndef NET_UDP_HPP
#define NET_UDP_HPP

// UDP (RFC 768) — header build/parse plus a small fixed table of UDP
// listeners (DHCP on port 68, DNS on port 53/ephemeral). Payloads are
// delivered synchronously to the registered callback.

#include "../types.hpp"

namespace Net {
namespace Udp {

typedef void (*Handler)(uint32_t src_ip, uint16_t src_port,
                        const uint8_t* data, size_t len, void* user);

void init();

// Send `len` bytes from `src_port` to `dst_ip:dst_port`. Returns true if
// the datagram was handed to the IPv4 layer.
bool send(uint16_t src_port, uint32_t dst_ip, uint16_t dst_port,
          const uint8_t* data, size_t len);

// Register (or replace) the handler for a local port. Pass nullptr to
// unregister. The table holds a fixed number of listeners.
bool bind(uint16_t local_port, Handler handler, void* user);

// Deliver one UDP datagram received by the IPv4 layer.
// dst_ip is the IPv4 destination of the datagram (our address or a broadcast);
// the checksum pseudo-header is built from it, not from our own address.
void on_packet(uint32_t src_ip, uint32_t dst_ip, const uint8_t* data, size_t len);

// Choose an unused ephemeral source port (49152..). Not thread-safe (single
// kernel loop, as everywhere else in this stack).
uint16_t ephemeral_port();

} // namespace Udp
} // namespace Net

#endif
