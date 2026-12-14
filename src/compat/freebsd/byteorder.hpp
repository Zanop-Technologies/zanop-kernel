// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- FreeBSD network-driver compatibility layer (see
// LICENSES/exempt/BSD-drivers-exception.txt). Original to Zanop; may be
// redistributed under BSD-3-Clause instead of the kernel's AGPL-3.0.

#ifndef COMPAT_FREEBSD_BYTEORDER_HPP
#define COMPAT_FREEBSD_BYTEORDER_HPP

// <sys/endian.h> and <sys/byteorder.h> coverage for FreeBSD NIC drivers.
//
// Every Intel NIC is little-endian native on x86-64, so the "host" forms
// (htobe16/be16toh/htole16/...) are identity on this target. We still name
// them so that driver sources written with explicit byte order compile
// unchanged, and we record BYTE_ORDER so the driver's #if branches pick the
// same path FreeBSD would.

#include "types.hpp"

namespace freebsd {

inline uint16_t bswap16(uint16_t v) { return static_cast<uint16_t>((v >> 8) | (v << 8)); }
inline uint32_t bswap32(uint32_t v) {
    return (v >> 24) | ((v >> 8) & 0x0000FF00u) | ((v << 8) & 0x00FF0000u) | (v << 24);
}
inline uint64_t bswap64(uint64_t v) {
    return (static_cast<uint64_t>(bswap32(static_cast<uint32_t>(v))) << 32) |
            bswap32(static_cast<uint32_t>(v >> 32));
}

// Unaligned accessors used with `bus_space_read_*` on descriptor fields.
template <typename T> inline T load_le(const volatile void* p) {
    T value;
    const volatile uint8_t* b = static_cast<const volatile uint8_t*>(p);
    uint8_t* out = reinterpret_cast<uint8_t*>(&value);
    for (size_t i = 0; i < sizeof(T); ++i) out[i] = b[i];
    return value;
}

} // namespace freebsd

// x86-64 is little endian (little-endian 1). Values match FreeBSD's
// <machine/endian.h> for the purposes of the #if BYTE_ORDER == LITTLE_ENDIAN
// checks that litter NIC drivers.
#define LITTLE_ENDIAN 1234
#define BIG_ENDIAN    4321
#define BYTE_ORDER    LITTLE_ENDIAN
#define _LITTLE_ENDIAN LITTLE_ENDIAN
#define _BIG_ENDIAN    BIG_ENDIAN
#define _BYTE_ORDER   BYTE_ORDER

// Host <-> big endian (network order).
using freebsd::bswap16;
using freebsd::bswap32;
using freebsd::bswap64;
inline uint16_t htobe16(uint16_t v) { return bswap16(v); }
inline uint32_t htobe32(uint32_t v) { return bswap32(v); }
inline uint64_t htobe64(uint64_t v) { return bswap64(v); }
inline uint16_t be16toh(uint16_t v) { return bswap16(v); }
inline uint32_t be32toh(uint32_t v) { return bswap32(v); }
inline uint64_t be64toh(uint64_t v) { return bswap64(v); }

// Host <-> little endian (identity on x86-64).
inline uint16_t htole16(uint16_t v) { return v; }
inline uint32_t htole32(uint32_t v) { return v; }
inline uint64_t htole64(uint64_t v) { return v; }
inline uint16_t le16toh(uint16_t v) { return v; }
inline uint32_t le32toh(uint32_t v) { return v; }
inline uint64_t le64toh(uint64_t v) { return v; }

// FreeBSD's <sys/byteorder.h> big-endian spellings (network order).
inline uint16_t htobe16_(uint16_t v) { return be16toh(v); }
inline uint32_t htonl_(uint32_t v) { return be32toh(v); }

// Network byte order: the little-endian host swaps.
inline uint16_t htons(uint16_t v) { return bswap16(v); }
inline uint16_t ntohs(uint16_t v) { return bswap16(v); }
inline uint32_t htonl(uint32_t v) { return bswap32(v); }
inline uint32_t ntohl(uint32_t v) { return bswap32(v); }

#endif
