// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- FreeBSD network-driver compatibility layer (see
// LICENSES/exempt/BSD-drivers-exception.txt). Original to Zanop; may be
// redistributed under BSD-3-Clause instead of the kernel's AGPL-3.0.

#ifndef COMPAT_FREEBSD_MBUF_HPP
#define COMPAT_FREEBSD_MBUF_HPP

// <sys/mbuf.h> replacement for FreeBSD network drivers.
//
// FreeBSD NIC drivers don't copy packets: the receive path fills an mbuf and
// the transmit path walks a chain with m_copydata()/m_len. Zanop's stack
// passes flat byte buffers, so mbufs here are simple fixed-capacity packet
// buffers allocated from a bounded static pool, which is what the driver
// contract actually needs:
//
//   - one mbuf per free slot, never more than MBUF_MAX in flight
//   - m_len/m_pkthdr.len describe a single-segment frame
//   - m_append()/m_copydata() move flat payload bytes
//   - M_GETFCS/M_SETFCS, M_IPV4_CSUM_IN_OK etc. stay as flag bits
//
// The struct itself lives at global scope (struct mbuf), exactly as in
// FreeBSD, so driver sources that use `struct mbuf*` directly work.

#include "types.hpp"
#include "forward.hpp"
#include "errno.hpp"

constexpr uint32_t MBUF_DATA_MAX = 2048;      // standard MTU + headers
constexpr uint32_t MBUF_MAX      = 256;       // bounded pool, like a slab
constexpr uint32_t MBUF_NONE     = 0xFFFFFFFFu;

struct mbuf {
    uint8_t  data[MBUF_DATA_MAX];
    uint32_t m_len;              // bytes of valid payload
    uint32_t m_flags;            // M_* flags
    uint32_t m_next;             // index of next mbuf in a chain (MBUF_NONE = none)
    uint32_t m_refs;             // additional references
    uint32_t m_type;             // MT_DATA / MT_HEADER
    uint32_t m_data_off;         // offset of valid payload inside data[]
    struct m_pkthdr {
        uint32_t len;            // total frame length
        uint32_t flowid;         // hash slot
        uint8_t  eh_type;        // ethertype hint
    } m_pkthdr;
    bool     m_has_pkthdr;
};
typedef struct mbuf* mbuf_t;

// Flags. Only the ones drivers test or set are meaningful here.
constexpr uint32_t M_EXT        = 0x0001;
constexpr uint32_t M_PKTHDR     = 0x0002;
constexpr uint32_t M_EOP        = 0x0004;
constexpr uint32_t M_PROTO1     = 0x0008;
constexpr uint32_t M_PROMISC    = 0x0010;
constexpr uint32_t M_VLANTAG    = 0x0020;
constexpr uint32_t M_BCAST      = 0x0040;
constexpr uint32_t M_MCAST      = 0x0080;
constexpr uint32_t M_GETFCS     = 0x0100;
constexpr uint32_t M_IPV4_CSUM_IN_OK     = 0x0200;
constexpr uint32_t M_IPV4_CSUM_IN_BAD    = 0x0400;
constexpr uint32_t M_TCP_CSUM_IN_OK      = 0x0800;
constexpr uint32_t M_TCP_CSUM_IN_BAD     = 0x1000;
constexpr uint32_t M_UDP_CSUM_IN_OK      = 0x2000;
constexpr uint32_t M_UDP_CSUM_IN_BAD     = 0x4000;

constexpr uint32_t MT_DATA   = 0;
constexpr uint32_t MT_HEADER = 1;

namespace freebsd {

// Allocate/free a single mbuf. m_getjcl is used by Intel's RX path with
// jumbo/standard sizes; both map to the same fixed pool.
void* mbuf_pool_init(void);
struct mbuf* m_getjcl(int how, int type, int flags, int size);
struct mbuf* m_get(int how, int type);
struct mbuf* m_getm2(struct mbuf* m, int len, int how, int type, int flags);
void m_freem(struct mbuf* m);
void m_free(struct mbuf* m);
void m_adj(struct mbuf* m, int len);

// Payload access. m_append() appends bytes (false if over capacity).
bool m_append(struct mbuf* m, const void* data, uint32_t len);
uint32_t m_copydata(const struct mbuf* m, uint32_t off, uint32_t len, void* buf);
uint32_t m_copym(const struct mbuf* m, uint32_t off, uint32_t len, int how,
                 struct mbuf** mp);

// Flat view helpers used by the driver glue: the payload pointer is
// `m->data + m->m_data_off` and its length is m->m_len.
inline const uint8_t* m_payload(const struct mbuf* m) {
    return m->data + m->m_data_off;
}
inline uint8_t* m_payload_mut(struct mbuf* m) { return m->data + m->m_data_off; }

} // namespace freebsd

using freebsd::m_getjcl;
using freebsd::m_get;
using freebsd::m_getm2;
using freebsd::m_freem;
using freebsd::m_free;
using freebsd::m_adj;
using freebsd::m_append;
using freebsd::m_copydata;
using freebsd::m_copym;
using freebsd::m_payload;
using freebsd::m_payload_mut;

#define MHLEN  MBUF_DATA_MAX
#define MLEN   MBUF_DATA_MAX
#define MJUM9BYTES  9216
#define MJUM16BYTES 16384

#endif
