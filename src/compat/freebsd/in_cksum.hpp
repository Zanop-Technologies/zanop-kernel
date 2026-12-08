// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- FreeBSD network-driver compatibility layer (see
// LICENSES/exempt/BSD-drivers-exception.txt). Original to Zanop; may be
// redistributed under BSD-3-Clause instead of the kernel's AGPL-3.0.

#ifndef COMPAT_FREEBSD_IN_CKSUM_HPP
#define COMPAT_FREEBSD_IN_CKSUM_HPP

// <netinet/in.h>, <netinet/in_cksum.h> and <netinet/ip.h> checksum bits
// used by FreeBSD NIC drivers.
//
// Intel drivers compute the IPv4 header checksum with in_cksum() while
// assembling transmit frames (and the receive path uses the hardware-provided
// in_pseudo()/CSUM_* results). We provide the real arithmetic so the driver
// produces correct checksums, and the flag constants so its offload paths
// select the same branches. CSUM_* flags themselves are insertion controls
// for the descriptor; the descriptor write is what the driver does.

#include "types.hpp"
#include "byteorder.hpp"

namespace freebsd {

// RFC 1071 one's-complement checksum over `len` bytes. Returns 0 for a
// buffer that already carries a valid checksum.
uint16_t in_cksum(const void* addr, int len);
// in_cksum_skip(): the same sum starting `skip` bytes into the buffer.
uint16_t in_cksum_skip(const void* addr, int len, int skip);

// Pseudo-header checksum used by UDP/TCP offload: fold the source and
// destination addresses, protocol and length, then the payload checksum.
inline uint16_t in_pseudo(uint32_t dst, uint32_t src, uint32_t len) {
    uint32_t sum = dst + src + htonl_(len);
    while (sum >> 16) sum = (sum & 0xFFFFu) + (sum >> 16);
    return static_cast<uint16_t>(~sum);
}

// IP/TCP/UDP header field offsets (also in <netinet/ip.h>).
constexpr int IP_HDR_SIZE = 20;
constexpr int TCP_HDR_SIZE = 20;
constexpr int UDP_HDR_SIZE = 8;

// CSUM_* descriptor flags (FreeBSD <netinet/in.h>). The Intel descriptor
// cmd fields and these bits are aligned, which is why the drivers pass the
// mbuf's csum flags straight into the descriptor.
constexpr uint32_t CSUM_IP        = 0x0001;
constexpr uint32_t CSUM_TCP       = 0x0002;
constexpr uint32_t CSUM_UDP       = 0x0004;
constexpr uint32_t CSUM_IP_FRAGS  = 0x0008;
constexpr uint32_t CSUM_FRAGMENT  = 0x0010;
constexpr uint32_t CSUM_TSO       = 0x0020;
constexpr uint32_t CSUM_IP_CHECKED    = 0x0100;
constexpr uint32_t CSUM_IP_VALID      = 0x0200;
constexpr uint32_t CSUM_DATA_VALID    = 0x0400;
constexpr uint32_t CSUM_PSEUDO_HDR    = 0x0800;

} // namespace freebsd

using freebsd::in_cksum;
using freebsd::in_cksum_skip;
using freebsd::in_pseudo;
using freebsd::CSUM_IP;
using freebsd::CSUM_TCP;
using freebsd::CSUM_UDP;
using freebsd::CSUM_IP_FRAGS;
using freebsd::CSUM_FRAGMENT;
using freebsd::CSUM_TSO;
using freebsd::CSUM_IP_CHECKED;
using freebsd::CSUM_IP_VALID;
using freebsd::CSUM_DATA_VALID;
using freebsd::CSUM_PSEUDO_HDR;

#endif
