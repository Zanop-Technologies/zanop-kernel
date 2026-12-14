// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- publishes FreeBSD ifnets in the NIC registry.
//
// An upstream driver (if_em.c) ends its attach with ether_ifattach(). The
// attach hook installed here wraps that ifnet in a Net::Nic so the IPv4/ARP/
// DHCP stack can use it like the native driver:
//
//   transmit : Nic::send  -> mbuf -> if_transmit() -> driver if_start/transmit
//   receive  : driver -> if_input() -> Net::nic_receive() -> Nic queue
//   link     : ifp->if_link_state (set by if_link_state_change in the driver)
//   mac/mtu  : ifp->if_lladdr / if_mtu
//
// Nic's entry points are plain function pointers without a context argument,
// so each bound interface gets its own set of trampolines (template slots).

#include "freebsd_glue.hpp"
#include "nic.hpp"
#include "../compat/freebsd/ifnet.hpp"
#include "../compat/freebsd/ifset.hpp"
#include "../compat/freebsd/mbuf.hpp"

namespace Net {
namespace freebsd_glue {

namespace {

constexpr int MAX_BOUND = 4;
struct ifnet* g_ifp[MAX_BOUND];
Nic*          g_nic[MAX_BOUND];
char          g_name[MAX_BOUND][NIC_NAME_MAX];
int           g_bound = 0;

template <int N> bool t_present() {
    return g_ifp[N] != nullptr && (g_ifp[N]->if_drv_flags & IFF_DRV_RUNNING) != 0;
}

template <int N> bool t_send(const uint8_t* frame, uint16_t len) {
    struct ifnet* ifp = g_ifp[N];
    if (ifp == nullptr || frame == nullptr || len == 0 || len > MCLBYTES) return false;
    struct mbuf* m = m_getjcl(M_NOWAIT, MT_DATA, M_PKTHDR, MCLBYTES);
    if (m == nullptr) return false;
    for (uint16_t i = 0; i < len; ++i) m->m_data[i] = static_cast<char>(frame[i]);
    m->m_len = len;
    m->m_pkthdr.len = len;
    m->m_pkthdr.rcvif = nullptr;
    return if_transmit(ifp, m) == 0;   // the driver (or queue) owns m now
}

template <int N> uint16_t t_poll(uint8_t* buffer, uint16_t len) {
    return nic_dequeue(g_nic[N], buffer, len);
}

template <int N> bool t_link() {
    return g_ifp[N] != nullptr && g_ifp[N]->if_link_state == LINK_STATE_UP;
}

template <int N> void t_stats(uint64_t& rx, uint64_t& tx, uint64_t& rxd, uint64_t& txd) {
    struct ifnet* ifp = g_ifp[N];
    if (ifp == nullptr) { rx = tx = rxd = txd = 0; return; }
    rx  = if_getcounter(ifp, IFCOUNTER_IPACKETS);
    tx  = if_getcounter(ifp, IFCOUNTER_OPACKETS);
    rxd = if_getcounter(ifp, IFCOUNTER_IERRORS) + if_getcounter(ifp, IFCOUNTER_IQDROPS);
    txd = if_getcounter(ifp, IFCOUNTER_OERRORS) + if_getcounter(ifp, IFCOUNTER_OQDROPS);
}

template <int N> void fill(Nic& nic) {
    nic.present = t_present<N>;
    nic.send = t_send<N>;
    nic.poll_recv = t_poll<N>;
    nic.link_up = t_link<N>;
    nic.get_stats = t_stats<N>;
}

void bind(struct ifnet* ifp) {
    if (ifp == nullptr || g_bound >= MAX_BOUND) return;
    const int slot = g_bound;

    Nic nic{};
    size_t n = 0;
    for (; n + 1 < NIC_NAME_MAX && ifp->if_name[n] != '\0'; ++n) g_name[slot][n] = ifp->if_name[n];
    g_name[slot][n] = '\0';
    nic.name = g_name[slot];
    nic.driver = "FreeBSD";   // driver name comes from the interface (em0, igb0, ...)
    for (int i = 0; i < 6; ++i) nic.mac[i] = ifp->if_lladdr[i];
    nic.mtu = static_cast<uint16_t>(ifp->if_mtu);
    nic.baudrate = ifp->if_baudrate;
    // FreeBSD's ether_ifattach() points if_input at ether_input(); drivers such
    // as igb call it through the pointer. Ours hands frames to the NIC registry.
    if (ifp->if_input == nullptr) ifp->if_input = freebsd::if_input;
    g_ifp[slot] = ifp;
    switch (slot) {
    case 0: fill<0>(nic); break;
    case 1: fill<1>(nic); break;
    case 2: fill<2>(nic); break;
    default: fill<3>(nic); break;
    }
    const int index = register_nic(nic);
    if (index < 0) { g_ifp[slot] = nullptr; return; }
    ++g_bound;
    g_nic[slot] = nic_by_index(static_cast<size_t>(index));
    ifp->if_nic = g_nic[slot];
}

} // anonymous namespace

void install_ifnet_binding() { if_set_attach_hook(bind); }

// ether_ifattach() runs in the middle of the driver's attach; the hardware is
// only brought up the FreeBSD way afterwards, by `ifconfig <if> up`, which is
// SIOCSIFFLAGS with IFF_UP. Do that for every bound interface.
void bring_up_bound() {
    for (int i = 0; i < g_bound; ++i) {
        struct ifnet* ifp = g_ifp[i];
        if (ifp == nullptr || ifp->if_ioctl == nullptr) continue;
        ifp->if_flags |= IFF_UP;
        struct ifreq ifr{};
        ifr.ifr_flags = static_cast<short>(ifp->if_flags);
        ifp->if_ioctl(ifp, freebsd::SIOCSIFFLAGS, reinterpret_cast<caddr_t>(&ifr));
    }
}

} // namespace freebsd_glue
} // namespace Net
