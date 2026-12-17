// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- FreeBSD network-driver compatibility layer (see
// LICENSES/exempt/BSD-drivers-exception.txt). Original to Zanop; may be
// redistributed under BSD-3-Clause instead of the kernel's AGPL-3.0.

#ifndef COMPAT_FREEBSD_IFNET_HPP
#define COMPAT_FREEBSD_IFNET_HPP

// <net/if.h>, <net/if_var.h>, <net/if_types.h> and <net/ethernet.h> for
// FreeBSD network drivers.
//
// FreeBSD 11's if_em.c never pokes at struct ifnet; it goes through the
// opaque if_t accessor API (if_getflags, if_setcapenablebit, if_dequeue,
// if_inc_counter, ...). This header provides that API with FreeBSD's
// semantics, backed by a real struct ifnet that carries:
//
//   - flags, driver flags, capabilities, hwassist, MTU, baudrate, link state
//   - a send queue (if_snd): FIFO of mbuf chains with a length limit,
//     drained by the driver with if_dequeue() and refilled with
//     if_sendq_prepend() when the ring is full
//   - 64-bit per-interface counters (IFCOUNTER_*) and a get_counter hook
//   - the link-level address and a multicast address list
//   - the driver entry points: init, ioctl, start, transmit, qflush
//
// Zanop has no ifconfig, route table or socket layer: the NIC registry
// (src/net/nic.hpp) stays the interface database, and if_input() hands
// frames to it.
//
// struct ifnet lives at global scope, exactly as in FreeBSD.

#include "types.hpp"
#include "forward.hpp"
#include "mbuf.hpp"
#include "ifmedia.hpp"
#include "queue.hpp"

namespace Net { struct Nic; }

// Driver flags for ifp->if_drv_flags (FreeBSD names).
#define IFF_DRV_RUNNING 0x0040
#define IFF_DRV_OACTIVE 0x0400

// Interface flags ifp->if_flags (FreeBSD values).
#define IFF_UP          0x0001
#define IFF_BROADCAST   0x0002
#define IFF_DEBUG       0x0004
#define IFF_LOOPBACK    0x0008
#define IFF_POINTOPOINT 0x0010
#define IFF_RUNNING     IFF_DRV_RUNNING
#define IFF_NOARP       0x0080
#define IFF_PROMISC     0x0100
#define IFF_ALLMULTI    0x0200
#define IFF_OACTIVE     IFF_DRV_OACTIVE
#define IFF_SIMPLEX     0x0800
#define IFF_LINK0       0x1000
#define IFF_LINK1       0x2000
#define IFF_LINK2       0x4000
#define IFF_MULTICAST   0x8000
#define IFF_CANTCONFIG  0x10000

// Link states (ifp->if_link_state).
#define LINK_STATE_UNKNOWN 0
#define LINK_STATE_DOWN    1
#define LINK_STATE_UP      2

// Interface types (<net/if_types.h>).
#define IFT_OTHER 1
#define IFT_ETHER 6

// IFCAP_* (<net/if.h>, FreeBSD 11 values).
#define IFCAP_RXCSUM        0x00001
#define IFCAP_TXCSUM        0x00002
#define IFCAP_NETCONS       0x00004
#define IFCAP_VLAN_MTU      0x00008
#define IFCAP_VLAN_HWTAGGING 0x00010
#define IFCAP_JUMBO_MTU     0x00020
#define IFCAP_POLLING       0x00040
#define IFCAP_VLAN_HWCSUM   0x00080
#define IFCAP_TSO4          0x00100
#define IFCAP_TSO6          0x00200
#define IFCAP_LRO           0x00400
#define IFCAP_WOL_UCAST     0x00800
#define IFCAP_WOL_MCAST     0x01000
#define IFCAP_WOL_MAGIC     0x02000
#define IFCAP_TOE4          0x04000
#define IFCAP_TOE6          0x08000
#define IFCAP_VLAN_HWFILTER 0x10000
#define IFCAP_VLAN_HWTSO    0x40000
#define IFCAP_LINKSTATE     0x80000
#define IFCAP_NETMAP        0x100000
#define IFCAP_RXCSUM_IPV6   0x200000
#define IFCAP_TXCSUM_IPV6   0x400000

#define IFCAP_HWCSUM_IPV6   (IFCAP_RXCSUM_IPV6 | IFCAP_TXCSUM_IPV6)
#define IFCAP_HWCSUM        (IFCAP_RXCSUM | IFCAP_TXCSUM)
#define IFCAP_TSO           (IFCAP_TSO4 | IFCAP_TSO6)
#define IFCAP_WOL           (IFCAP_WOL_UCAST | IFCAP_WOL_MCAST | IFCAP_WOL_MAGIC)
#define IFCAP_TOE           (IFCAP_TOE4 | IFCAP_TOE6)
#define IFCAP_CANTCHANGE    (IFCAP_NETMAP)
#define IFCAP_ALL_HW_CSM    IFCAP_HWCSUM

#define IFNAMSIZ 16

// ---- struct ifreq (<net/if.h>) --------------------------------------------
struct sockaddr {
    uint8_t  sa_len;
    uint8_t  sa_family;
    char     sa_data[14];
};

#define AF_LINK 18

// <net/if_dl.h>: link-level address, as carried by multicast list entries.
struct sockaddr_dl {
    uint8_t  sdl_len;
    uint8_t  sdl_family;      // AF_LINK
    uint16_t sdl_index;
    uint8_t  sdl_type;
    uint8_t  sdl_nlen;        // interface name length
    uint8_t  sdl_alen;        // link address length
    uint8_t  sdl_slen;
    char     sdl_data[46];
};
#define LLADDR(s) (reinterpret_cast<char*>((s)->sdl_data) + (s)->sdl_nlen)

// A multicast list entry as drivers that walk ifp->if_multiaddrs see it.
// The list is a view rebuilt from the flat if_mcast[] array.
struct ifmultiaddr {
    TAILQ_ENTRY(ifmultiaddr) ifma_link;
    struct sockaddr*         ifma_addr;
    struct sockaddr_dl       ifma_sdl;
};

// An interface address as drivers walking ifp->if_addrhead see it. Only the
// link-level address is ever present; the IP stack here keeps its own.
struct ifaddr {
    TAILQ_ENTRY(ifaddr) ifa_link;
    struct sockaddr*    ifa_addr;
};

struct ifreq {
    char ifr_name[IFNAMSIZ];
    union {
        struct sockaddr ifru_addr;
        struct sockaddr ifru_dstaddr;
        struct sockaddr ifru_broadaddr;
        short   ifru_flags[2];
        short   ifru_index;
        int     ifru_jid;
        int     ifru_metric;
        int     ifru_mtu;
        int     ifru_phys;
        int     ifru_media;
        char*   ifru_data;
        int     ifru_cap[2];
        unsigned int ifru_fib;
    } ifr_ifru;
};
#define ifr_addr      ifr_ifru.ifru_addr
#define ifr_dstaddr   ifr_ifru.ifru_dstaddr
#define ifr_broadaddr ifr_ifru.ifru_broadaddr
#define ifr_flags     ifr_ifru.ifru_flags[0]
#define ifr_flagshigh ifr_ifru.ifru_flags[1]
#define ifr_metric    ifr_ifru.ifru_metric
#define ifr_mtu       ifr_ifru.ifru_mtu
#define ifr_media     ifr_ifru.ifru_media
#define ifr_data      ifr_ifru.ifru_data
#define ifr_reqcap    ifr_ifru.ifru_cap[0]
#define ifr_curcap    ifr_ifru.ifru_cap[1]

// ---- counters (<net/if_var.h>) --------------------------------------------
typedef enum {
    IFCOUNTER_IPACKETS = 0,
    IFCOUNTER_IERRORS,
    IFCOUNTER_OPACKETS,
    IFCOUNTER_OERRORS,
    IFCOUNTER_COLLISIONS,
    IFCOUNTER_IBYTES,
    IFCOUNTER_OBYTES,
    IFCOUNTER_IMCASTS,
    IFCOUNTER_OMCASTS,
    IFCOUNTER_IQDROPS,
    IFCOUNTER_OQDROPS,
    IFCOUNTER_NOPROTO,
    IFCOUNTERS
} ift_counter;

// Driver entry-point types.
typedef void     (*if_init_fn_t)(void*);
typedef int      (*if_ioctl_fn_t)(struct ifnet*, u_long, caddr_t);
typedef void     (*if_start_fn_t)(struct ifnet*);
typedef int      (*if_transmit_fn_t)(struct ifnet*, struct mbuf*);
typedef void     (*if_qflush_fn_t)(struct ifnet*);
typedef uint64_t (*if_get_counter_t)(struct ifnet*, ift_counter);

// The send queue (struct ifqueue in FreeBSD).
struct ifqueue {
    struct mbuf* ifq_head;
    struct mbuf* ifq_tail;
    int          ifq_len;
    int          ifq_maxlen;
    int          ifq_drops;
    int          ifq_ready;      // IFQ_SET_READY
};

#define IF_MAX_MULTI 128

struct ifnet {
    char        if_name[IFNAMSIZ];
    void*       if_softc;
    void*       if_dev;          // device_t of the owning driver instance
    Net::Nic*   if_nic;          // registry slot this ifp is bound to
    int         if_flags;
    int         if_drv_flags;
    int         if_link_state;
    int         if_type;
    int         if_mtu;
    int         if_capabilities;
    int         if_capenable;
    uint32_t    if_hwassist;
    uint64_t    if_baudrate;
    int         if_hdrlen;       // link-level header length (14 or 18)
    unsigned int if_hw_tsomax;
    unsigned int if_hw_tsomaxsegcount;
    unsigned int if_hw_tsomaxsegsize;
    void*       if_vlantrunk;    // non-null while any vlan(4) sits on this ifp
    uint8_t     if_lladdr[6];
    int         if_mcast_count;
    uint8_t     if_mcast[IF_MAX_MULTI][6];
    TAILQ_HEAD(, ifmultiaddr) if_multiaddrs;   // view of if_mcast[]
    TAILQ_HEAD(, ifaddr) if_addrhead;          // always empty
    struct ifmultiaddr if_ma[IF_MAX_MULTI];
    struct ifqueue if_snd;
    uint64_t    if_counters[IFCOUNTERS];
    // Driver entry points (set through if_set*fn()).
    if_init_fn_t     if_init;
    if_ioctl_fn_t    if_ioctl;
    if_start_fn_t    if_start;
    if_transmit_fn_t if_transmit;
    if_qflush_fn_t   if_qflush;
    if_get_counter_t if_get_counter;
    // Input hook. The driver may set this or call if_input() directly.
    void      (*if_input)(struct ifnet* ifp, struct mbuf* m);
};
typedef struct ifnet* if_t;

namespace freebsd {

// ---- life cycle ------------------------------------------------------------
// if_gethandle() returns a zeroed, unattached ifnet (NULL on exhaustion);
// if_initname() names it "<name><unit>"; if_attach_ifp() makes it visible
// (a name given by if_initname() is kept, otherwise prefix+auto unit);
// ether_ifattach() is if_gethandle()'s Ethernet counterpart.
struct ifnet* if_gethandle(uint8_t type);
void if_initname(struct ifnet* ifp, const char* name, int unit);
int  if_attach_ifp(struct ifnet* ifp, const char* prefix, int type);

// Optional observer called once for every interface that attaches. The
// kernel installs one to publish each ifnet in the NIC registry
// (src/net/freebsd_nic.cpp); host tests leave it unset.
typedef void (*if_attach_hook_t)(struct ifnet*);
void if_set_attach_hook(if_attach_hook_t hook);
void if_detach_ifp(struct ifnet* ifp);
void if_free(struct ifnet* ifp);
inline struct ifnet* if_alloc(uint8_t type) { return if_gethandle(type); }
inline void if_addr_rlock(struct ifnet*) {}
inline void if_addr_runlock(struct ifnet*) {}
inline void if_maddr_rlock(struct ifnet*) {}
inline void if_maddr_runlock(struct ifnet*) {}
void ether_ifattach(struct ifnet* ifp, const uint8_t* lla);
void ether_ifdetach(struct ifnet* ifp);
int  ether_ioctl(struct ifnet* ifp, u_long cmd, caddr_t data);

// ---- receive / transmit ----------------------------------------------------
// Hand a received frame to the upper layers: flattens the mbuf chain into the
// NIC registry receive path (the stack's own buffer, not the driver's) and
// frees the chain.
void if_input(struct ifnet* ifp, struct mbuf* m);

// Send queue. if_enqueue() is the stack side (ENOBUFS and a dropped mbuf when
// full), if_dequeue()/if_sendq_prepend() the driver side.
int  if_enqueue(struct ifnet* ifp, struct mbuf* m);
struct mbuf* if_dequeue(struct ifnet* ifp);
void if_sendq_prepend(struct ifnet* ifp, struct mbuf* m);
int  if_sendq_empty(struct ifnet* ifp);
void if_setsendqlen(struct ifnet* ifp, int len);
void if_setsendqready(struct ifnet* ifp);
void if_qflush(struct ifnet* ifp);        // driver hook, else free the queue
void if_start(struct ifnet* ifp);         // run the driver start routine
int  if_transmit(struct ifnet* ifp, struct mbuf* m);   // stack -> driver: if_transmit hook, else queue + start

// Carrier reporting.
void if_link_state_change(struct ifnet* ifp, int state);

// Logging: routes to the console via freebsd::printf.
void if_printf(struct ifnet* ifp, const char* fmt, ...)
    __attribute__((format(printf, 2, 3)));

// ---- lookup ----------------------------------------------------------------
struct ifnet* ifunit(const char* name);
struct ifnet* ifunit_ref(const char* name);
int  if_get_index(struct ifnet* ifp);
const char* if_name(struct ifnet* ifp);

// ---- accessors (the opaque if_t API) ---------------------------------------
void*    if_getsoftc(struct ifnet* ifp);
void     if_setsoftc(struct ifnet* ifp, void* softc);
void     if_setdev(struct ifnet* ifp, void* dev);
int      if_getflags(struct ifnet* ifp);
int      if_setflags(struct ifnet* ifp, int flags);
int      if_setflagbits(struct ifnet* ifp, int set, int clear);
int      if_getdrvflags(struct ifnet* ifp);
int      if_setdrvflags(struct ifnet* ifp, int flags);
int      if_setdrvflagbits(struct ifnet* ifp, int set, int clear);
int      if_getcapabilities(struct ifnet* ifp);
int      if_setcapabilities(struct ifnet* ifp, int caps);
int      if_setcapabilitiesbit(struct ifnet* ifp, int set, int clear);
int      if_getcapenable(struct ifnet* ifp);
int      if_setcapenable(struct ifnet* ifp, int caps);
int      if_setcapenablebit(struct ifnet* ifp, int set, int clear);
int      if_togglecapenable(struct ifnet* ifp, int mask);
int      if_getmtu(struct ifnet* ifp);
int      if_setmtu(struct ifnet* ifp, int mtu);
int      if_setifheaderlen(struct ifnet* ifp, int len);
uint64_t if_getbaudrate(struct ifnet* ifp);
void     if_setbaudrate(struct ifnet* ifp, uint64_t baudrate);
int      if_sethwassist(struct ifnet* ifp, int mask);
int      if_sethwassistbits(struct ifnet* ifp, int set, int clear);
inline void if_clearhwassist(struct ifnet* ifp) { if_sethwassist(ifp, 0); }
uint32_t if_gethwassist(struct ifnet* ifp);
const uint8_t* if_getlladdr(struct ifnet* ifp);

// Driver entry points.
void if_setinitfn(struct ifnet* ifp, if_init_fn_t fn);
void if_setioctlfn(struct ifnet* ifp, if_ioctl_fn_t fn);
void if_setstartfn(struct ifnet* ifp, if_start_fn_t fn);
void if_settransmitfn(struct ifnet* ifp, if_transmit_fn_t fn);
void if_setqflushfn(struct ifnet* ifp, if_qflush_fn_t fn);
void if_setgetcounterfn(struct ifnet* ifp, if_get_counter_t fn);

// Counters.
uint64_t if_getcounter(struct ifnet* ifp, ift_counter cnt);
uint64_t if_get_counter_default(struct ifnet* ifp, ift_counter cnt);
void     if_inc_counter(struct ifnet* ifp, ift_counter cnt, int64_t inc);

// Multicast list. if_addmulti()/if_delmulti() are the stack side; the driver
// reads the list with if_multiaddr_count()/if_multiaddr_array().
int  if_addmulti(struct ifnet* ifp, const uint8_t* mac);
int  if_delmulti(struct ifnet* ifp, const uint8_t* mac);
int  if_multiaddr_count(struct ifnet* ifp, int max);
int  if_multiaddr_array(struct ifnet* ifp, void* mta, int* cnt, int max);

// VLAN. Per-packet tag access works on the mbuf; trunk state is a flag the
// vlan layer sets while any vlan interface sits on this one.
void     if_setvtag(struct mbuf* m, uint16_t tag);
uint16_t if_getvtag(struct mbuf* m);
void     if_setrcvif(struct mbuf* m, struct ifnet* ifp);
int      if_vlantrunkinuse(struct ifnet* ifp);
void     if_vlancap(struct ifnet* ifp);

// Generic interface ioctl (SIOCSIFFLAGS, SIOCGIFMTU, ...): the stack-side
// commands are handled here, anything else is forwarded to the driver's
// ioctl entry point.
int if_ioctl(struct ifnet* ifp, unsigned long cmd, void* data);

// Promiscuous mode, forwarded to the NIC registry.
void if_set_promisc(struct ifnet* ifp, bool on);
bool if_get_promisc(struct ifnet* ifp);

} // namespace freebsd

using freebsd::if_gethandle;
using freebsd::if_initname;
using freebsd::if_attach_ifp;
using freebsd::if_set_attach_hook;
using freebsd::if_detach_ifp;
using freebsd::if_free;
using freebsd::if_alloc;
using freebsd::if_addr_rlock;
using freebsd::if_addr_runlock;
using freebsd::if_maddr_rlock;
using freebsd::if_maddr_runlock;
#define IF_LLADDR(ifp)  (reinterpret_cast<const char*>((ifp)->if_lladdr))
#define VLAN_CAPABILITIES(ifp) do { (void)(ifp); } while (0)
using freebsd::ether_ifattach;
using freebsd::ether_ifdetach;
using freebsd::ether_ioctl;
using freebsd::if_input;
using freebsd::if_enqueue;
using freebsd::if_dequeue;
using freebsd::if_sendq_prepend;
using freebsd::if_sendq_empty;
using freebsd::if_setsendqlen;
using freebsd::if_setsendqready;
using freebsd::if_qflush;
using freebsd::if_start;
using freebsd::if_transmit;
using freebsd::if_link_state_change;
using freebsd::if_printf;
using freebsd::ifunit;
using freebsd::ifunit_ref;
using freebsd::if_get_index;
using freebsd::if_name;
using freebsd::if_getsoftc;
using freebsd::if_setsoftc;
using freebsd::if_setdev;
using freebsd::if_getflags;
using freebsd::if_setflags;
using freebsd::if_setflagbits;
using freebsd::if_getdrvflags;
using freebsd::if_setdrvflags;
using freebsd::if_setdrvflagbits;
using freebsd::if_getcapabilities;
using freebsd::if_setcapabilities;
using freebsd::if_setcapabilitiesbit;
using freebsd::if_getcapenable;
using freebsd::if_setcapenable;
using freebsd::if_setcapenablebit;
using freebsd::if_togglecapenable;
using freebsd::if_getmtu;
using freebsd::if_setmtu;
using freebsd::if_setifheaderlen;
using freebsd::if_getbaudrate;
using freebsd::if_setbaudrate;
using freebsd::if_sethwassist;
using freebsd::if_sethwassistbits;
using freebsd::if_clearhwassist;
using freebsd::if_gethwassist;
using freebsd::if_getlladdr;
using freebsd::if_setinitfn;
using freebsd::if_setioctlfn;
using freebsd::if_setstartfn;
using freebsd::if_settransmitfn;
using freebsd::if_setqflushfn;
using freebsd::if_setgetcounterfn;
using freebsd::if_getcounter;
using freebsd::if_get_counter_default;
using freebsd::if_inc_counter;
using freebsd::if_addmulti;
using freebsd::if_delmulti;
using freebsd::if_multiaddr_count;
using freebsd::if_multiaddr_array;
using freebsd::if_setvtag;
using freebsd::if_getvtag;
using freebsd::if_setrcvif;
using freebsd::if_vlantrunkinuse;
using freebsd::if_vlancap;
using freebsd::if_ioctl;
using freebsd::if_set_promisc;
using freebsd::if_get_promisc;

// FreeBSD spells the attach/detach calls without the _ifp suffix at call
// sites (if_attach(ifp)). Map them here so driver sources match upstream.
#define if_attach(ifp)  if_attach_ifp((ifp), "em", IFT_ETHER)
#define if_detach(ifp)  if_detach_ifp(ifp)

#endif
