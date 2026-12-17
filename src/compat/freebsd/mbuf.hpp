// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- FreeBSD network-driver compatibility layer (see
// LICENSES/exempt/BSD-drivers-exception.txt). Original to Zanop; may be
// redistributed under BSD-3-Clause instead of the kernel's AGPL-3.0.

#ifndef COMPAT_FREEBSD_MBUF_HPP
#define COMPAT_FREEBSD_MBUF_HPP

// <sys/mbuf.h> for FreeBSD network drivers.
//
// A faithful subset of the FreeBSD 11 mbuf: a header with m_next/m_nextpkt,
// an m_data pointer into either the small inline buffer (m_dat) or an
// external buffer (a "cluster"), a packet header on the first mbuf of a
// chain, and the M_* / CSUM_* flags drivers test. Drivers use mtod(),
// m_pkthdr.csum_flags and friends exactly as upstream does.
//
// Differences from FreeBSD, none of them visible to a driver:
//   - clusters are plain heap blocks (malloc), freed with the mbuf;
//   - there is no reference counting on clusters (m_copym is not provided,
//     m_dup copies);
//   - allocation never sleeps: M_WAITOK behaves like M_NOWAIT.
//
// The struct lives at global scope, as in FreeBSD.

#include "types.hpp"
#include "forward.hpp"
#include "errno.hpp"
#include "malloc.hpp"   // M_NOWAIT, M_ZERO

struct ifnet;

#define MSIZE        256
#define MLEN         (MSIZE - 64)       // data bytes in an inline mbuf
#define MHLEN        (MLEN - 32)        // ... when it also carries a packet header
#define MCLBYTES     2048
#define MJUMPAGESIZE 4096
#define MJUM9BYTES   9216
#define MJUM16BYTES  16384
#define MINCLSIZE    (MHLEN + 1)

// m_flags
#define M_EXT        0x00000001
#define M_PKTHDR     0x00000002
#define M_EOR        0x00000004
#define M_RDONLY     0x00000008
#define M_PROTO1     0x00000010
#define M_BCAST      0x00000020
#define M_MCAST      0x00000040
#define M_PROMISC    0x00000080
#define M_VLANTAG    0x00000100
#define M_FLOWID     0x00000200
#define M_HASFCS     0x00000400    // the frame still carries its FCS
#define M_NOFREE     0x00000800

// Allocation types.
#define MT_DATA      1
#define MT_HEADER    MT_DATA

// m_pkthdr.csum_flags (FreeBSD 11 values)
#define CSUM_IP          0x00000001
#define CSUM_IP_UDP      0x00000002
#define CSUM_IP_TCP      0x00000004
#define CSUM_IP_SCTP     0x00000008
#define CSUM_IP_TSO      0x00000010
#define CSUM_IP6_UDP     0x00000020
#define CSUM_IP6_TCP     0x00000040
#define CSUM_IP6_SCTP    0x00000080
#define CSUM_IP_FRAGS    0x00000100
#define CSUM_IP_CHECKED  0x00000100
#define CSUM_IP_VALID    0x00000200
#define CSUM_DATA_VALID  0x00000400
#define CSUM_PSEUDO_HDR  0x00000800
#define CSUM_SCTP_VALID  0x00001000
#define CSUM_L3_CALC     0x01000000
#define CSUM_TCP         CSUM_IP_TCP
#define CSUM_UDP         CSUM_IP_UDP
#define CSUM_TSO         (CSUM_IP_TSO | CSUM_IP6_TSO)
#define CSUM_IP6_TSO     0x00000000
#define CSUM_TCP_IPV6    CSUM_IP6_TCP
#define CSUM_UDP_IPV6    CSUM_IP6_UDP

// RSS hash types (only "none" is ever reported by this layer).
#define M_HASHTYPE_NONE       0
#define M_HASHTYPE_RSS_TCP_IPV4 1
#define M_HASHTYPE_RSS_IPV4   2
#define M_HASHTYPE_RSS_IPV6   4
#define M_HASHTYPE_RSS_TCP_IPV6 5
#define M_HASHTYPE_RSS_IPV6_EX 6
#define M_HASHTYPE_RSS_TCP_IPV6_EX 7
#define M_HASHTYPE_OPAQUE_HASH 254
#define M_HASHTYPE_OPAQUE     255
#define M_HASHTYPE_GET(m)     ((m)->m_pkthdr.rsstype)
#define M_HASHTYPE_SET(m, v)  ((m)->m_pkthdr.rsstype = (v))
#define M_HASHTYPE_CLEAR(m)   ((m)->m_pkthdr.rsstype = M_HASHTYPE_NONE)

struct m_hdr_ext {
    void*    ext_buf;       // start of the external buffer
    uint32_t ext_size;      // its size
    int      ext_type;
};

struct pkthdr {
    struct ifnet* rcvif;
    int           len;         // total length of the whole chain
    uint32_t      flowid;
    uint32_t      rsstype;
    uint64_t      csum_flags;
    uint32_t      csum_data;
    uint16_t      tso_segsz;
    uint16_t      ether_vtag;
};

struct mbuf {
    struct mbuf*  m_next;
    struct mbuf*  m_nextpkt;
    char*         m_data;
    int           m_len;
    int           m_flags;
    short         m_type;
    struct pkthdr m_pkthdr;
    struct m_hdr_ext m_ext;
    char          m_dat[MLEN];
};

#define mtod(m, t)      ((t)((m)->m_data))
#define M_WRITABLE(m)   (((m)->m_flags & M_RDONLY) == 0)
#define M_LEADINGSPACE(m)  ((m)->m_data - (((m)->m_flags & M_EXT) ? (char*)(m)->m_ext.ext_buf : (m)->m_dat))
#define M_TRAILINGSPACE(m) ((((m)->m_flags & M_EXT) ? (char*)(m)->m_ext.ext_buf + (m)->m_ext.ext_size : (m)->m_dat + MLEN) - ((m)->m_data + (m)->m_len))

// Moves the packet header (and M_PKTHDR) from `from` to `to`.
#define M_MOVE_PKTHDR(to, from)  m_move_pkthdr((to), (from))

#define MGETHDR(m, how, type)  ((m) = m_gethdr((how), (type)))
#define MGET(m, how, type)     ((m) = m_get((how), (type)))

namespace freebsd {

struct mbuf* m_get(int how, int type);
struct mbuf* m_gethdr(int how, int type);
// An mbuf with an external buffer of at least `size` bytes. `flags` may
// contain M_PKTHDR and M_ZERO.
struct mbuf* m_getjcl(int how, int type, int flags, int size);
inline struct mbuf* m_getcl(int how, int type, int flags) { return m_getjcl(how, type, flags, MCLBYTES); }
struct mbuf* m_free(struct mbuf* m);            // returns m->m_next
void         m_freem(struct mbuf* m);           // the whole chain
void         m_adj(struct mbuf* m, int len);    // len > 0: drop from the head, < 0: from the tail
struct mbuf* m_pullup(struct mbuf* m, int len); // first `len` bytes contiguous, or free the chain and return null
struct mbuf* m_dup(const struct mbuf* m, int how);   // one flat copy of the chain
struct mbuf* m_collapse(struct mbuf* m, int how, int maxfrags);
// m_defrag(): one flat mbuf; on failure the original chain is untouched.
inline struct mbuf* m_defrag(struct mbuf* m, int how) { return m_collapse(m, how, 1); }
void         m_move_pkthdr(struct mbuf* to, struct mbuf* from);
int          m_append(struct mbuf* m, int len, const void* data);
void         m_copydata(const struct mbuf* m, int off, int len, void* buf);
int          m_length(const struct mbuf* m);    // bytes in the chain

} // namespace freebsd

using freebsd::m_get;
using freebsd::m_gethdr;
using freebsd::m_getjcl;
using freebsd::m_getcl;
using freebsd::m_free;
using freebsd::m_freem;
using freebsd::m_adj;
using freebsd::m_pullup;
using freebsd::m_dup;
using freebsd::m_collapse;
using freebsd::m_defrag;
using freebsd::m_move_pkthdr;
using freebsd::m_append;
using freebsd::m_copydata;
using freebsd::m_length;

#endif
