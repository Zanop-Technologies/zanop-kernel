#ifndef NET_IPV4_ADDR_HPP
#define NET_IPV4_ADDR_HPP

// Pure IPv4 address helpers, kept free of any driver or kernel dependency so
// they can be unit-tested on the host (tests/net/test_ipv4_addr.cpp).
// All addresses are in host byte order.

#include "../types.hpp"

namespace Net {

constexpr uint32_t IPV4_LIMITED_BROADCAST = 0xFFFFFFFFu;

// True for the limited broadcast (255.255.255.255) and, once the interface
// has a real subnet, for that subnet's directed broadcast (host bits all 1).
// Broadcasts go to the Ethernet broadcast MAC and must never be ARPed for.
inline bool ipv4_is_broadcast(uint32_t dst, uint32_t own_ip, uint32_t netmask,
                              bool configured) {
    if (dst == IPV4_LIMITED_BROADCAST) return true;
    // /0 and /32 have no directed broadcast address.
    if (!configured || netmask == 0 || netmask == 0xFFFFFFFFu) return false;
    return dst == (own_ip | ~netmask);
}

} // namespace Net

#endif
