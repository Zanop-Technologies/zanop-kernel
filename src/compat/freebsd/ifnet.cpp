// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- FreeBSD network-driver compatibility layer (see
// LICENSES/exempt/BSD-drivers-exception.txt). Original to Zanop; may be
// redistributed under BSD-3-Clause instead of the kernel's AGPL-3.0.

// ifnet: the interface handle, its accessors, the send queue, counters,
// multicast list and the ether_* attach/ioctl helpers (FreeBSD net/if.c,
// net/if_ethersubr.c). Receive (if_input) and logging (if_printf) reach the
// NIC registry and the console, so they live in compat.cpp.

#include "ifnet.hpp"
#include "ifset.hpp"
#include "errno.hpp"
#include "malloc.hpp"
#include "sysctl.hpp"     // printf

namespace freebsd {

namespace {

constexpr int MAX_IFS = 8;
struct ifnet* g_attached[MAX_IFS];
int g_attached_count = 0;
int g_unit_counter = 0;

// "<name><unit>" into the fixed name buffer.
void compose_name(struct ifnet* ifp, const char* name, int unit) {
    int n = 0;
    if (name != nullptr) {
        while (name[n] != '\0' && n < IFNAMSIZ - 6) { ifp->if_name[n] = name[n]; ++n; }
    }
    char digits[8];
    int d = 0;
    if (unit < 0) unit = 0;
    do { digits[d++] = static_cast<char>('0' + unit % 10); unit /= 10; } while (unit != 0 && d < 5);
    while (d > 0) ifp->if_name[n++] = digits[--d];
    ifp->if_name[n] = '\0';
}

bool mac_equal(const uint8_t* a, const uint8_t* b) {
    for (int i = 0; i < 6; ++i) if (a[i] != b[i]) return false;
    return true;
}

void queue_free(struct ifqueue* q) {
    while (q->ifq_head != nullptr) {
        struct mbuf* m = q->ifq_head;
        q->ifq_head = m->m_nextpkt;
        m->m_nextpkt = nullptr;
        m_freem(m);
    }
    q->ifq_tail = nullptr;
    q->ifq_len = 0;
}

} // anonymous namespace

// ---- life cycle --------------------------------------------------------------

struct ifnet* if_gethandle(uint8_t type) {
    auto* ifp = static_cast<struct ifnet*>(malloc(sizeof(struct ifnet), nullptr, M_NOWAIT));
    if (ifp == nullptr) return nullptr;
    __builtin_memset(ifp, 0, sizeof(*ifp));
    ifp->if_type = type;
    ifp->if_mtu = ETHERMTU;
    ifp->if_link_state = LINK_STATE_UNKNOWN;
    ifp->if_snd.ifq_maxlen = 50;          // FreeBSD's ifqmaxlen
    TAILQ_INIT(&ifp->if_multiaddrs);
    TAILQ_INIT(&ifp->if_addrhead);
    return ifp;
}

void if_initname(struct ifnet* ifp, const char* name, int unit) {
    if (ifp != nullptr) compose_name(ifp, name, unit);
}

static if_attach_hook_t g_attach_hook = nullptr;

void if_set_attach_hook(if_attach_hook_t hook) { g_attach_hook = hook; }

int if_attach_ifp(struct ifnet* ifp, const char* prefix, int type) {
    if (ifp == nullptr) return EINVAL;
    if (g_attached_count >= MAX_IFS) return ENOMEM;
    for (int i = 0; i < g_attached_count; ++i) if (g_attached[i] == ifp) return EEXIST;

    // A name from if_initname() is kept; otherwise prefix + next unit.
    if (ifp->if_name[0] == '\0') compose_name(ifp, prefix, g_unit_counter++);

    ifp->if_type = type;
    if (ifp->if_mtu == 0) ifp->if_mtu = ETHERMTU;
    ifp->if_link_state = LINK_STATE_DOWN;
    g_attached[g_attached_count++] = ifp;
    printf("ifnet: %s attached\n", ifp->if_name);
    if (g_attach_hook != nullptr) g_attach_hook(ifp);
    return 0;
}

void if_detach_ifp(struct ifnet* ifp) {
    if (ifp == nullptr) return;
    ifp->if_drv_flags &= ~IFF_DRV_RUNNING;
    for (int i = 0; i < g_attached_count; ++i) {
        if (g_attached[i] == ifp) {
            for (int j = i; j + 1 < g_attached_count; ++j) g_attached[j] = g_attached[j + 1];
            g_attached[--g_attached_count] = nullptr;
            break;
        }
    }
}

void if_free(struct ifnet* ifp) {
    if (ifp == nullptr) return;
    if_detach_ifp(ifp);
    queue_free(&ifp->if_snd);
    free(ifp, nullptr);
}

void ether_ifattach(struct ifnet* ifp, const uint8_t* lla) {
    if (ifp == nullptr) return;
    if (lla != nullptr) __builtin_memcpy(ifp->if_lladdr, lla, 6);
    ifp->if_mtu = ETHERMTU;
    ifp->if_hdrlen = ETHER_HDR_LEN;
    ifp->if_flags |= IFF_BROADCAST | IFF_MULTICAST;
    if (ifp->if_baudrate == 0) ifp->if_baudrate = 10000000ull;
    if_attach_ifp(ifp, "eth", IFT_ETHER);
}

void ether_ifdetach(struct ifnet* ifp) { if_detach_ifp(ifp); }

int ether_ioctl(struct ifnet* ifp, u_long cmd, caddr_t data) {
    if (ifp == nullptr) return EINVAL;
    auto* ifr = reinterpret_cast<struct ifreq*>(data);
    switch (cmd) {
    case SIOCSIFADDR:
        // An address assignment brings the interface up.
        if (ifp->if_init != nullptr) ifp->if_init(ifp->if_softc);
        return 0;
    case SIOCGIFADDR:
        if (ifr == nullptr) return EINVAL;
        __builtin_memcpy(ifr->ifr_addr.sa_data, ifp->if_lladdr, 6);
        return 0;
    case SIOCSIFMTU:
        if (ifr == nullptr || ifr->ifr_mtu > ETHERMTU) return EINVAL;
        ifp->if_mtu = ifr->ifr_mtu;
        return 0;
    default:
        return EINVAL;
    }
}

// ---- send queue --------------------------------------------------------------

int if_enqueue(struct ifnet* ifp, struct mbuf* m) {
    if (ifp == nullptr || m == nullptr) return EINVAL;
    struct ifqueue* q = &ifp->if_snd;
    if (q->ifq_len >= q->ifq_maxlen) {
        ++q->ifq_drops;
        if_inc_counter(ifp, IFCOUNTER_OQDROPS, 1);
        m_freem(m);
        return ENOBUFS;
    }
    m->m_nextpkt = nullptr;
    if (q->ifq_tail != nullptr) q->ifq_tail->m_nextpkt = m; else q->ifq_head = m;
    q->ifq_tail = m;
    ++q->ifq_len;
    return 0;
}

struct mbuf* if_dequeue(struct ifnet* ifp) {
    if (ifp == nullptr) return nullptr;
    struct ifqueue* q = &ifp->if_snd;
    struct mbuf* m = q->ifq_head;
    if (m == nullptr) return nullptr;
    q->ifq_head = m->m_nextpkt;
    if (q->ifq_head == nullptr) q->ifq_tail = nullptr;
    m->m_nextpkt = nullptr;
    --q->ifq_len;
    return m;
}

void if_sendq_prepend(struct ifnet* ifp, struct mbuf* m) {
    if (ifp == nullptr || m == nullptr) return;
    struct ifqueue* q = &ifp->if_snd;
    m->m_nextpkt = q->ifq_head;
    q->ifq_head = m;
    if (q->ifq_tail == nullptr) q->ifq_tail = m;
    ++q->ifq_len;       // a requeued packet may exceed maxlen by design
}

int if_sendq_empty(struct ifnet* ifp) {
    return ifp == nullptr || ifp->if_snd.ifq_len == 0;
}

void if_setsendqlen(struct ifnet* ifp, int len) {
    if (ifp != nullptr && len > 0) ifp->if_snd.ifq_maxlen = len;
}

void if_setsendqready(struct ifnet* ifp) {
    if (ifp != nullptr) ifp->if_snd.ifq_ready = 1;
}

void if_qflush(struct ifnet* ifp) {
    if (ifp == nullptr) return;
    if (ifp->if_qflush != nullptr) ifp->if_qflush(ifp);
    else queue_free(&ifp->if_snd);
}

void if_start(struct ifnet* ifp) {
    if (ifp != nullptr && ifp->if_start != nullptr) ifp->if_start(ifp);
}

int if_transmit(struct ifnet* ifp, struct mbuf* m) {
    if (ifp == nullptr || m == nullptr) return EINVAL;
    if (ifp->if_transmit != nullptr) return ifp->if_transmit(ifp, m);
    const int error = if_enqueue(ifp, m);
    if (error == 0) if_start(ifp);
    return error;
}

void if_link_state_change(struct ifnet* ifp, int state) {
    if (ifp == nullptr) return;
    ifp->if_link_state = state;
}

// ---- lookup ------------------------------------------------------------------

struct ifnet* ifunit(const char* name) {
    if (name == nullptr) return nullptr;
    for (int i = 0; i < g_attached_count; ++i) {
        const char* a = g_attached[i]->if_name;
        int j = 0;
        while (a[j] != '\0' && a[j] == name[j]) ++j;
        if (a[j] == '\0' && name[j] == '\0') return g_attached[i];
    }
    return nullptr;
}

struct ifnet* ifunit_ref(const char* name) { return ifunit(name); }

int if_get_index(struct ifnet* ifp) {
    for (int i = 0; i < g_attached_count; ++i) if (g_attached[i] == ifp) return i + 1;
    return 0;
}

const char* if_name(struct ifnet* ifp) { return ifp ? ifp->if_name : nullptr; }

// ---- accessors ---------------------------------------------------------------

void* if_getsoftc(struct ifnet* ifp) { return ifp ? ifp->if_softc : nullptr; }
void  if_setsoftc(struct ifnet* ifp, void* softc) { if (ifp) ifp->if_softc = softc; }
void  if_setdev(struct ifnet* ifp, void* dev) { if (ifp) ifp->if_dev = dev; }

int if_getflags(struct ifnet* ifp) { return ifp ? ifp->if_flags : 0; }
int if_setflags(struct ifnet* ifp, int flags) { if (ifp) ifp->if_flags = flags; return 0; }
int if_setflagbits(struct ifnet* ifp, int set, int clear) {
    if (ifp) ifp->if_flags = (ifp->if_flags & ~clear) | set;
    return 0;
}
int if_getdrvflags(struct ifnet* ifp) { return ifp ? ifp->if_drv_flags : 0; }
int if_setdrvflags(struct ifnet* ifp, int flags) { if (ifp) ifp->if_drv_flags = flags; return 0; }
int if_setdrvflagbits(struct ifnet* ifp, int set, int clear) {
    if (ifp) ifp->if_drv_flags = (ifp->if_drv_flags & ~clear) | set;
    return 0;
}

int if_getcapabilities(struct ifnet* ifp) { return ifp ? ifp->if_capabilities : 0; }
int if_setcapabilities(struct ifnet* ifp, int caps) { if (ifp) ifp->if_capabilities = caps; return 0; }
int if_setcapabilitiesbit(struct ifnet* ifp, int set, int clear) {
    if (ifp) ifp->if_capabilities = (ifp->if_capabilities & ~clear) | set;
    return 0;
}
int if_getcapenable(struct ifnet* ifp) { return ifp ? ifp->if_capenable : 0; }
int if_setcapenable(struct ifnet* ifp, int caps) { if (ifp) ifp->if_capenable = caps; return 0; }
int if_setcapenablebit(struct ifnet* ifp, int set, int clear) {
    if (ifp) ifp->if_capenable = (ifp->if_capenable & ~clear) | set;
    return 0;
}
int if_togglecapenable(struct ifnet* ifp, int mask) {
    if (ifp) ifp->if_capenable ^= mask;
    return 0;
}

int if_getmtu(struct ifnet* ifp) { return ifp ? ifp->if_mtu : 0; }
int if_setmtu(struct ifnet* ifp, int mtu) {
    if (ifp == nullptr || mtu < 68) return EINVAL;
    ifp->if_mtu = mtu;
    return 0;
}
int if_setifheaderlen(struct ifnet* ifp, int len) { if (ifp) ifp->if_hdrlen = len; return 0; }

uint64_t if_getbaudrate(struct ifnet* ifp) { return ifp ? ifp->if_baudrate : 0; }
void if_setbaudrate(struct ifnet* ifp, uint64_t baudrate) { if (ifp) ifp->if_baudrate = baudrate; }
int if_sethwassist(struct ifnet* ifp, int mask) { if (ifp) ifp->if_hwassist = static_cast<uint32_t>(mask); return 0; }
int if_sethwassistbits(struct ifnet* ifp, int set, int clear) {
    if (ifp) ifp->if_hwassist = (ifp->if_hwassist & ~static_cast<uint32_t>(clear)) | static_cast<uint32_t>(set);
    return 0;
}
uint32_t if_gethwassist(struct ifnet* ifp) { return ifp ? ifp->if_hwassist : 0; }

const uint8_t* if_getlladdr(struct ifnet* ifp) { return ifp ? ifp->if_lladdr : nullptr; }

void if_setinitfn(struct ifnet* ifp, if_init_fn_t fn)         { if (ifp) ifp->if_init = fn; }
void if_setioctlfn(struct ifnet* ifp, if_ioctl_fn_t fn)       { if (ifp) ifp->if_ioctl = fn; }
void if_setstartfn(struct ifnet* ifp, if_start_fn_t fn)       { if (ifp) ifp->if_start = fn; }
void if_settransmitfn(struct ifnet* ifp, if_transmit_fn_t fn) { if (ifp) ifp->if_transmit = fn; }
void if_setqflushfn(struct ifnet* ifp, if_qflush_fn_t fn)     { if (ifp) ifp->if_qflush = fn; }
void if_setgetcounterfn(struct ifnet* ifp, if_get_counter_t fn) { if (ifp) ifp->if_get_counter = fn; }

// ---- counters ----------------------------------------------------------------

uint64_t if_get_counter_default(struct ifnet* ifp, ift_counter cnt) {
    if (ifp == nullptr || static_cast<int>(cnt) < 0 || cnt >= IFCOUNTERS) return 0;
    return ifp->if_counters[cnt];
}

uint64_t if_getcounter(struct ifnet* ifp, ift_counter cnt) {
    if (ifp == nullptr) return 0;
    if (ifp->if_get_counter != nullptr) return ifp->if_get_counter(ifp, cnt);
    return if_get_counter_default(ifp, cnt);
}

void if_inc_counter(struct ifnet* ifp, ift_counter cnt, int64_t inc) {
    if (ifp == nullptr || static_cast<int>(cnt) < 0 || cnt >= IFCOUNTERS) return;
    ifp->if_counters[cnt] += static_cast<uint64_t>(inc);
}

// ---- multicast ---------------------------------------------------------------

// Rebuild the TAILQ view that drivers walk (if_multiaddrs) from if_mcast[].
static void multi_rebuild(struct ifnet* ifp) {
    TAILQ_INIT(&ifp->if_multiaddrs);
    for (int i = 0; i < ifp->if_mcast_count; ++i) {
        struct ifmultiaddr* ma = &ifp->if_ma[i];
        __builtin_memset(ma, 0, sizeof(*ma));
        ma->ifma_sdl.sdl_len = sizeof(struct sockaddr_dl);
        ma->ifma_sdl.sdl_family = AF_LINK;
        ma->ifma_sdl.sdl_type = IFT_ETHER;
        ma->ifma_sdl.sdl_alen = 6;
        __builtin_memcpy(ma->ifma_sdl.sdl_data, ifp->if_mcast[i], 6);
        ma->ifma_addr = reinterpret_cast<struct sockaddr*>(&ma->ifma_sdl);
        TAILQ_INSERT_TAIL(&ifp->if_multiaddrs, ma, ifma_link);
    }
}

int if_addmulti(struct ifnet* ifp, const uint8_t* mac) {
    if (ifp == nullptr || mac == nullptr || !ETHER_IS_MULTICAST(mac)) return EINVAL;
    for (int i = 0; i < ifp->if_mcast_count; ++i) {
        if (mac_equal(ifp->if_mcast[i], mac)) return 0;
    }
    if (ifp->if_mcast_count >= IF_MAX_MULTI) return ENOMEM;
    __builtin_memcpy(ifp->if_mcast[ifp->if_mcast_count++], mac, 6);
    multi_rebuild(ifp);
    return 0;
}

int if_delmulti(struct ifnet* ifp, const uint8_t* mac) {
    if (ifp == nullptr || mac == nullptr) return EINVAL;
    for (int i = 0; i < ifp->if_mcast_count; ++i) {
        if (mac_equal(ifp->if_mcast[i], mac)) {
            for (int j = i; j + 1 < ifp->if_mcast_count; ++j) {
                __builtin_memcpy(ifp->if_mcast[j], ifp->if_mcast[j + 1], 6);
            }
            --ifp->if_mcast_count;
            multi_rebuild(ifp);
            return 0;
        }
    }
    return ENOENT;
}

int if_multiaddr_count(struct ifnet* ifp, int max) {
    if (ifp == nullptr) return 0;
    return (max >= 0 && ifp->if_mcast_count > max) ? max : ifp->if_mcast_count;
}

int if_multiaddr_array(struct ifnet* ifp, void* mta, int* cnt, int max) {
    if (ifp == nullptr || mta == nullptr || cnt == nullptr) return EINVAL;
    const int n = if_multiaddr_count(ifp, max);
    for (int i = 0; i < n; ++i) {
        __builtin_memcpy(static_cast<uint8_t*>(mta) + i * 6, ifp->if_mcast[i], 6);
    }
    *cnt = n;
    return 0;
}

// ---- vlan --------------------------------------------------------------------

void if_setvtag(struct mbuf* m, uint16_t tag) {
    if (m == nullptr) return;
    m->m_pkthdr.ether_vtag = tag;
    m->m_flags |= M_VLANTAG;
}

uint16_t if_getvtag(struct mbuf* m) {
    return (m != nullptr && (m->m_flags & M_VLANTAG)) ? m->m_pkthdr.ether_vtag : 0;
}

void if_setrcvif(struct mbuf* m, struct ifnet* ifp) {
    if (m != nullptr) m->m_pkthdr.rcvif = ifp;
}

int if_vlantrunkinuse(struct ifnet* ifp) {
    return ifp != nullptr && ifp->if_vlantrunk != nullptr;
}

void if_vlancap(struct ifnet*) {}   // no vlan(4) children to refresh

// ---- ioctl / promiscuous -----------------------------------------------------

int if_ioctl(struct ifnet* ifp, unsigned long cmd, void* data) {
    if (ifp == nullptr) return EINVAL;
    auto* ifr = static_cast<struct ifreq*>(data);

    switch (cmd) {
    case SIOCGIFFLAGS:
        if (ifr == nullptr) return EINVAL;
        ifr->ifr_flags = static_cast<short>(ifp->if_flags);
        ifr->ifr_flagshigh = static_cast<short>(static_cast<unsigned>(ifp->if_flags) >> 16);
        return 0;
    case SIOCGIFMTU:
        if (ifr == nullptr) return EINVAL;
        ifr->ifr_mtu = ifp->if_mtu;
        return 0;
    case SIOCGIFCAP:
        if (ifr == nullptr) return EINVAL;
        ifr->ifr_reqcap = ifp->if_capabilities;
        ifr->ifr_curcap = ifp->if_capenable;
        return 0;
    case SIOCSIFFLAGS:
        if (ifr == nullptr) return EINVAL;
        // Only the low 16 bits are settable; the driver then reacts to the
        // change (init/stop, promiscuous, allmulti).
        {
            // FreeBSD's IFF_CANTCHANGE: bits the driver and stack own.
            const int cantchange = IFF_BROADCAST | IFF_POINTOPOINT | IFF_DRV_RUNNING | IFF_DRV_OACTIVE |
                                   IFF_SIMPLEX | IFF_MULTICAST | IFF_ALLMULTI | IFF_LOOPBACK | IFF_CANTCONFIG;
            const int wanted = static_cast<int>(static_cast<unsigned short>(ifr->ifr_flags));
            ifp->if_flags = (ifp->if_flags & ~0xffff & ~IFF_CANTCONFIG) |
                            (wanted & ~cantchange) | (ifp->if_flags & cantchange & 0xffff);
            ifp->if_flags |= (ifp->if_flags & IFF_CANTCONFIG);
        }
        break;
    case SIOCADDMULTI:
        if (ifr == nullptr) return EINVAL;
        {
            const int e = if_addmulti(ifp, reinterpret_cast<const uint8_t*>(ifr->ifr_addr.sa_data));
            if (e != 0) return e;
        }
        break;
    case SIOCDELMULTI:
        if (ifr == nullptr) return EINVAL;
        {
            const int e = if_delmulti(ifp, reinterpret_cast<const uint8_t*>(ifr->ifr_addr.sa_data));
            if (e != 0) return e;
        }
        break;
    default:
        break;
    }

    if (ifp->if_ioctl != nullptr) return ifp->if_ioctl(ifp, cmd, static_cast<char*>(data));
    if (cmd == SIOCSIFMTU && ifr != nullptr) return if_setmtu(ifp, ifr->ifr_mtu);
    return cmd == SIOCSIFFLAGS || cmd == SIOCADDMULTI || cmd == SIOCDELMULTI ? 0 : EOPNOTSUPP;
}

void if_set_promisc(struct ifnet* ifp, bool on) {
    if (ifp == nullptr) return;
    if (on) ifp->if_flags |= IFF_PROMISC; else ifp->if_flags &= ~IFF_PROMISC;
}

bool if_get_promisc(struct ifnet* ifp) {
    return ifp != nullptr && (ifp->if_flags & IFF_PROMISC) != 0;
}

} // namespace freebsd
