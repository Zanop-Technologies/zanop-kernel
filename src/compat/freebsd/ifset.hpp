// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- FreeBSD network-driver compatibility layer (see
// LICENSES/exempt/BSD-drivers-exception.txt). Original to Zanop; may be
// redistributed under BSD-3-Clause instead of the kernel's AGPL-3.0.

#ifndef COMPAT_FREEBSD_IFSET_HPP
#define COMPAT_FREEBSD_IFSET_HPP

// <net/if.h> ioctl interface (SIOC*), <net/if_media.h>, <net/ethernet.h>,
// <net/bpf.h> and <net/if_vlan_var.h> constants used by FreeBSD NIC
// drivers.
//
// The drivers' ioctl handler is one big switch over SIOC*, and their attach
// path calls if_register_bpf()/ETHER_BPF_MTAP() to hand frames to packet
// taps. Zanop has no socket layer or BPF device, so these are constants plus
// no-op bpf taps; the ioctl command numbers still match FreeBSD's, so the
// switch selects the right branch and the driver's flag handling runs.

#include "types.hpp"
#include "ifnet.hpp"

namespace freebsd {

// Socket ioctl commands (FreeBSD <sys/sockio.h>).
constexpr unsigned long SIOCGIFADDR   = 0xc0206921;
constexpr unsigned long SIOCSIFADDR   = 0x8020690c;
constexpr unsigned long SIOCGIFNETMASK = 0xc0206925;
constexpr unsigned long SIOCSIFNETMASK = 0x80206916;
constexpr unsigned long SIOCGIFFLAGS  = 0xc0206911;
constexpr unsigned long SIOCSIFFLAGS  = 0x80206910;
constexpr unsigned long SIOCGIFCAP    = 0xc020691f;
constexpr unsigned long SIOCSIFCAP    = 0x8020691d;
constexpr unsigned long SIOCGIFMTU     = 0xc0206933;
constexpr unsigned long SIOCSIFMTU     = 0x80206934;
constexpr unsigned long SIOCGIFMEDIA  = 0xc0306938;
constexpr unsigned long SIOCSIFMEDIA  = 0xc0206937;
constexpr unsigned long SIOCGIFSTATUS = 0xc331693b;
constexpr unsigned long SIOCGIFSTATS  = 0xc0206922;
constexpr unsigned long SIOCADDMULTI  = 0x80206931;
constexpr unsigned long SIOCDELMULTI  = 0x80206932;
constexpr unsigned long SIOCGIFHWADDR = 0xc0206927;
constexpr unsigned long SIOCIFDESTROY = 0x80206978;
constexpr unsigned long SIOCSIFPROMISC = 0x80206938;

// Ethernet frame layout (<net/ethernet.h>).
constexpr int ETHER_ADDR_LEN = 6;
constexpr int ETHER_HDR_LEN  = 14;
constexpr int ETHER_MIN_LEN  = 60;
constexpr int ETHER_MAX_LEN  = 1518;
constexpr int ETHER_VLAN_ENCAP_LEN = 4;
constexpr int ETHER_MAX_LEN_JUMBO = 9018;
constexpr int ETHERMTU       = ETHER_MAX_LEN - ETHER_HDR_LEN - 4;   // 1500
constexpr int ETHERMIN       = ETHER_MIN_LEN - ETHER_HDR_LEN;        // 46
constexpr int ETHERMTU_JUMBO = ETHER_MAX_LEN_JUMBO - ETHER_HDR_LEN - 4;
constexpr int ETHER_CRC_LEN  = 4;
constexpr int ETHER_TYPE_LEN = 2;
constexpr uint16_t ETHERTYPE_IP  = 0x0800;
constexpr uint16_t ETHERTYPE_IPV6 = 0x86DD;
constexpr uint16_t ETHERTYPE_ARP = 0x0806;
constexpr uint16_t ETHERTYPE_VLAN = 0x8100;

struct ether_header {
    uint8_t  ether_dhost[ETHER_ADDR_LEN];
    uint8_t  ether_shost[ETHER_ADDR_LEN];
    uint16_t ether_type;
} __attribute__((packed));

struct ether_vlan_header {
    uint8_t  evl_dhost[ETHER_ADDR_LEN];
    uint8_t  evl_shost[ETHER_ADDR_LEN];
    uint16_t evl_encap_proto;
    uint16_t evl_tag;
    uint16_t evl_proto;
} __attribute__((packed));

#define ETHER_IS_MULTICAST(addr) (*(addr) & 0x01)
#define ETHER_IS_BROADCAST(addr) \
    ((addr)[0] & (addr)[1] & (addr)[2] & (addr)[3] & (addr)[4] & (addr)[5]) == 0xff

// VLAN tagging hook names the driver references (if_vlan_var.h).
#define VLAN_TAG_LEN 4
#define EVL_VLANOFTAG(tag) ((tag) & 0xFFF)
#define EVL_PRIOFTAG(tag)  (((tag) >> 13) & 0x7)
#define EVL_CFIOFTAG(tag)  (((tag) >> 12) & 0x1)

// BPF packet taps: no BPF device in Zanop, so these are no-ops that still
// consume the frame argument the way FreeBSD's macros do.
void ether_bpf_mtap(void* ifp, struct mbuf* m);
bool if_register_bpf(void* ifp);
void if_detach_bpf(void* ifp);
inline void if_etherbpfmtap(void* ifp, struct mbuf* m) { ether_bpf_mtap(ifp, m); }
#define ETHER_BPF_MTAP(_ifp, _m) ether_bpf_mtap(_ifp, _m)
#define BPF_MTAP(_ifp, _m)       ether_bpf_mtap(_ifp, _m)

// ether_vlanencap(): software VLAN tagging is not provided (the stack here
// never sets M_VLANTAG), so a tagged frame is dropped rather than sent untagged.
inline struct mbuf* ether_vlanencap(struct mbuf* m, uint16_t) { m_freem(m); return nullptr; }

} // namespace freebsd

using freebsd::ether_vlanencap;
using freebsd::ETHER_TYPE_LEN;
using freebsd::ether_bpf_mtap;
using freebsd::if_etherbpfmtap;
using freebsd::if_register_bpf;
using freebsd::if_detach_bpf;
using freebsd::ETHERTYPE_IP;
using freebsd::ETHERTYPE_IPV6;
using freebsd::ETHERTYPE_ARP;
using freebsd::ETHERTYPE_VLAN;
using freebsd::ETHERMTU;
using freebsd::ETHERMIN;
using freebsd::ETHERMTU_JUMBO;
using freebsd::ETHER_VLAN_ENCAP_LEN;
using freebsd::ETHER_MAX_LEN_JUMBO;
using freebsd::ether_header;
using freebsd::ether_vlan_header;

#endif
