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
constexpr unsigned long SIOCSIFCAP    = 0x8020691e;
constexpr unsigned long SIOCGIFMTU     = 0xc0206933;
constexpr unsigned long SIOCSIFMTU     = 0x80206934;
constexpr unsigned long SIOCGIFMEDIA  = 0xc0306938;
constexpr unsigned long SIOCSIFMEDIA  = 0x80206999;
constexpr unsigned long SIOCGIFSTATUS = 0xc331693b;
constexpr unsigned long SIOCGIFSTATS  = 0xc0206922;
constexpr unsigned long SIOCADDMULTI  = 0x80206931;
constexpr unsigned long SIOCDELMULTI  = 0x80206932;
constexpr unsigned long SIOCGIFHWADDR = 0xc0206927;
constexpr unsigned long SIOCIFDESTROY = 0x80206978;
constexpr unsigned long SIOCSIFPROMISC = 0x80206938;

// IFCAP_* bits the drivers advertise in if_capabilities.
constexpr uint64_t IFCAP_RXCSUM = 0x0000000000000100ull;
constexpr uint64_t IFCAP_TXCSUM = 0x0000000000000200ull;
constexpr uint64_t IFCAP_TSO4   = 0x0000000000004000ull;
constexpr uint64_t IFCAP_LRO    = 0x0000000000008000ull;
constexpr uint64_t IFCAP_VLAN_HWTAGGING = 0x0000000000001000ull;
constexpr uint64_t IFCAP_VLAN_MTU       = 0x0000000000002000ull;
constexpr uint64_t IFCAP_HWCSUM = (IFCAP_RXCSUM | IFCAP_TXCSUM);
constexpr uint64_t IFCAP_ALL_HW_CSM = IFCAP_HWCSUM;

// Ethernet frame layout (<net/ethernet.h>).
constexpr int ETHER_ADDR_LEN = 6;
constexpr int ETHER_HDR_LEN  = 14;
constexpr int ETHER_MIN_LEN  = 60;
constexpr int ETHER_MAX_LEN  = 1518;
constexpr int ETHER_CRC_LEN  = 4;
constexpr uint16_t ETHERTYPE_IP  = 0x0800;
constexpr uint16_t ETHERTYPE_ARP = 0x0806;
constexpr uint16_t ETHERTYPE_VLAN = 0x8100;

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
#define ETHER_BPF_MTAP(_ifp, _m) ether_bpf_mtap(_ifp, _m)
#define BPF_MTAP(_ifp, _m)       ether_bpf_mtap(_ifp, _m)

} // namespace freebsd

using freebsd::ether_bpf_mtap;
using freebsd::if_register_bpf;
using freebsd::if_detach_bpf;
using freebsd::IFCAP_RXCSUM;
using freebsd::IFCAP_TXCSUM;
using freebsd::IFCAP_TSO4;
using freebsd::IFCAP_LRO;
using freebsd::IFCAP_VLAN_HWTAGGING;
using freebsd::IFCAP_VLAN_MTU;
using freebsd::IFCAP_HWCSUM;
using freebsd::IFCAP_ALL_HW_CSM;
using freebsd::ETHERTYPE_IP;
using freebsd::ETHERTYPE_ARP;
using freebsd::ETHERTYPE_VLAN;

#endif
