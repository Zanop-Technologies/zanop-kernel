// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- FreeBSD network-driver compatibility layer (see
// LICENSES/exempt/BSD-drivers-exception.txt). Original to Zanop; may be
// redistributed under BSD-3-Clause instead of the kernel's AGPL-3.0.

#ifndef COMPAT_FREEBSD_IFNET_HPP
#define COMPAT_FREEBSD_IFNET_HPP

// <net/if.h>, <net/if_var.h> and <net/if_types.h> for FreeBSD network
// drivers.
//
// The FreeBSD e1000 family (if_em.c, if_lem.c, if_igb.c and their iflib
// backends) drives the interface through ifnet:
//
//   if_attach(ifp):  name the interface and make it visible to the stack
//   if_input(ifp, m): hand a received frame up to the stack
//   if_link_state_change(ifp, LINK_STATE_UP): report carrier
//   if_printf(ifp, ...): log to the console
//
// Zanop has no ifconfig/voting/MAC framework, so ifnet is a thin handle: the
// critical fields (if_name, if_softc, if_drv_flags, flags, media) are real,
// and the helpers reach into the NIC registry (src/net/nic.hpp) for link
// state. Drivers that follow the FreeBSD pattern (probe -> attach -> rx/tx ->
// stats -> detach) compile and link against this layer unchanged in shape.
//
// struct ifnet lives at global scope, exactly as in FreeBSD, so driver
// sources can use `struct ifnet*` directly.

#include "types.hpp"
#include "forward.hpp"
#include "mbuf.hpp"

namespace Net { struct Nic; }

// Driver flags for ifp->if_drv_flags (FreeBSD names).
#define IFF_DRV_RUNNING 0x0040
#define IFF_DRV_OACTIVE 0x4000

// Interface flags ifp->if_flags (FreeBSD values).
#define IFF_UP          0x0001
#define IFF_BROADCAST   0x0002
#define IFF_DEBUG       0x0004
#define IFF_LOOPBACK    0x0008
#define IFF_POINTOPOINT 0x0010
#define IFF_RUNNING     0x0040
#define IFF_SIMPLEX     0x0800
#define IFF_PROMISC     0x0100
#define IFF_ALLMULTI    0x0200
#define IFF_MULTICAST   0x8000
#define IFF_CANTCONFIG  0x10000

// Link states (ifp->if_link_state).
#define LINK_STATE_UNKNOWN 0
#define LINK_STATE_DOWN    1
#define LINK_STATE_UP      2

// Interface types (<net/if_types.h>).
#define IFT_ETHER 6

struct ifnet {
    char        if_name[16];
    void*       if_softc;
    Net::Nic*   if_nic;          // registry slot this ifp is bound to
    int         if_flags;
    int         if_drv_flags;
    int         if_link_state;
    int         if_type;
    int         if_mtu;
    uint64_t    if_baudrate;
    uint32_t    if_hwassist;
    uint64_t    if_capabilities;
    uint64_t    if_capenable;
    // 64-bit counters (FreeBSD exposes these as if_ibytes + if_obytes).
    uint64_t    if_ibytes;
    uint64_t    if_obytes;
    uint32_t    if_ipackets;
    uint32_t    if_opackets;
    uint32_t    if_ierrors;
    uint32_t    if_oerrors;
    uint32_t    if_eflags;
    // Input hook. The driver may set this or call if_input() directly.
    void      (*if_input)(struct ifnet* ifp, struct mbuf* m);
};
typedef struct ifnet* if_t;

namespace freebsd {

// Attach/detach. The prefix ("em", "igb", ...) plus an auto unit number
// names the interface ("em0"), exactly like FreeBSD's if_attach().
int  if_attach_ifp(struct ifnet* ifp, const char* prefix, int type);
void if_detach_ifp(struct ifnet* ifp);
void if_free(struct ifnet* ifp);

// Hand a received frame to the upper layers: copies the mbuf into the NIC
// registry receive path (the stack's own buffer, not the driver's).
void if_input(struct ifnet* ifp, struct mbuf* m);

// Driver -> stack transmit callback: Zanop sends through the NIC registry,
// but drivers register if_start during attach, so it must exist.
typedef int (*if_start_t)(struct ifnet* ifp);
void if_qflush(struct ifnet* ifp);
void if_start(struct ifnet* ifp);

// Carrier reporting.
void if_link_state_change(struct ifnet* ifp, int state);

// Logging: routes to the console via freebsd::printf.
void if_printf(struct ifnet* ifp, const char* fmt, ...)
    __attribute__((format(printf, 2, 3)));

// Interface lookup by name ("em0", "igb0", ...).
struct ifnet* ifunit(const char* name);
struct ifnet* ifunit_ref(const char* name);
int  if_get_index(struct ifnet* ifp);
const char* if_name(struct ifnet* ifp);
void* if_getsoftc(struct ifnet* ifp);

// Baudrate / offload / MTU helpers.
uint64_t if_getbaudrate(struct ifnet* ifp);
void if_setbaudrate(struct ifnet* ifp, uint64_t baudrate);
void if_sethwassist(struct ifnet* ifp, uint32_t mask);
uint32_t if_gethwassist(struct ifnet* ifp);
int  if_setmtu(struct ifnet* ifp, int mtu);

// Generic interface ioctl (SIOCSIFADDR, SIOCSIFFLAGS, SIOCGIFSTATS, ...).
// Only the flags/state commands are meaningful here.
int if_ioctl(struct ifnet* ifp, unsigned long cmd, void* data);

// Promiscuous mode, forwarded to the NIC registry.
void if_set_promisc(struct ifnet* ifp, bool on);
bool if_get_promisc(struct ifnet* ifp);

} // namespace freebsd

using freebsd::if_attach_ifp;
using freebsd::if_detach_ifp;
using freebsd::if_free;
using freebsd::if_input;
using freebsd::if_qflush;
using freebsd::if_start;
using freebsd::if_link_state_change;
using freebsd::if_printf;
using freebsd::ifunit;
using freebsd::ifunit_ref;
using freebsd::if_get_index;
using freebsd::if_name;
using freebsd::if_getsoftc;
using freebsd::if_getbaudrate;
using freebsd::if_setbaudrate;
using freebsd::if_sethwassist;
using freebsd::if_gethwassist;
using freebsd::if_setmtu;
using freebsd::if_ioctl;
using freebsd::if_set_promisc;
using freebsd::if_get_promisc;

// FreeBSD spells the attach/detach calls without the _ifp suffix at call
// sites (if_attach(ifp)). Map them here so driver sources match upstream.
#define if_attach(ifp)  if_attach_ifp((ifp), "em", IFT_ETHER)
#define if_detach(ifp)  if_detach_ifp(ifp)

#endif
