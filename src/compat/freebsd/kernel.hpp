// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- FreeBSD network-driver compatibility layer (see
// LICENSES/exempt/BSD-drivers-exception.txt). Original to Zanop; may be
// redistributed under BSD-3-Clause instead of the kernel's AGPL-3.0.

#ifndef COMPAT_FREEBSD_KERNEL_HPP
#define COMPAT_FREEBSD_KERNEL_HPP

// <sys/kernel.h> and <sys/systm.h> synchronisation primitives used by
// FreeBSD network drivers.
//
// - mtx_*: mutex no-ops. The kernel is single-core and interrupt handlers
//   run to completion; driver "locks" are therefore always uncontended.
// - condvar: no waiting threads on a single-core kernel.
// - ifmedia: fake link media so the drivers' link-state reporting compiles.
//
// The struct definitions (mtx, cv, ifmedia) live at global scope because
// driver sources embed them by value in their softc.

#include "types.hpp"
#include "bus.hpp"
#include "mbuf.hpp"
#include "module.hpp"

// Mutex / condition-variable stand-ins (single-core kernel).
struct mtx { int unused; };
struct cv  { int unused; };

// Lock class names and option bits; mtx_init() ignores them.
#define MTX_NETWORK_LOCK "network driver"
#define MTX_DEF   0x00000000
#define MTX_SPIN  0x00000001
#define MTX_DUPOK 0x00000002

struct ifmedia_entry { int media; };
struct ifmedia { int media; };

namespace freebsd {

void mtx_init(struct mtx* m, const char* name, const char* type, int opts);
void mtx_destroy(struct mtx* m);
void mtx_lock(struct mtx* m);
void mtx_unlock(struct mtx* m);
int  mtx_trylock(struct mtx* m);
int  mtx_owned(struct mtx* m);

// mtx_assert / MTX_ASSERT are common in the drivers.
void mt_assert_unused(void);
#define MTX_ASSERT(m, what) ((void)(m), (void)(what))
#define MA_OWNED 0
#define MA_NOTOWNED 1

// DELAY(us): busy-wait; panic(): print and halt (what a driver ASSERT does).
void DELAY(int microseconds);
[[noreturn]] void panic(const char* fmt, ...);

void cv_init(struct cv* cvp, const char* desc);
void cv_destroy(struct cv* cvp);
int  cv_wait_sig(struct cv* cvp, struct mtx* mp);

// Interface media: drivers call ifmedia_init()/ifmedia_add() while
// attaching, then report link state through media status. The values are
// kept so the driver's media plumbing compiles; Zanop's shell does not
// implement ifconfig, so the NIC registry (src/net/nic.hpp) is the
// interface database.
#define IFM_ETHER        0x00000020
#define IFM_10_T         0x00000002
#define IFM_100_TX       0x00000004
#define IFM_1000_T       0x00000008
#define IFM_AUTO         0x00000000
#define IFM_FDX          0x00100000
#define IFM_HDX          0x00200000
#define IFM_AVALID       0x00000001
#define IFM_ACTIVE       0x00000002

void ifmedia_init(struct ifmedia* ifm, int donothing, void* handler, void* arg);
void ifmedia_add(struct ifmedia* ifm, int media, int data, void* f);
void ifmedia_set(struct ifmedia* ifm, int media);
int  ifmedia_ioctl(struct ifnet* ifp, void* ifr, struct ifmedia* ifm, int cmd);

// DRIVER_MODULE / DEVICE_ATTACH registration idioms (see module.hpp). The
// real registration is driver_register(); these macros keep driver sources
// looking like upstream FreeBSD.
#define DRIVER_MODULE(name, bus, driver, devclass, evh, drv) \
    static const char* zanop_module_##name = #name
#define DEVICE_ATTACH(i) static int zanop_attach_##i

typedef struct if_ctx_s* if_ctx_t;   // used by ifdi_* registration

} // namespace freebsd

using freebsd::mtx_init;
using freebsd::mtx_destroy;
using freebsd::mtx_lock;
using freebsd::mtx_unlock;
using freebsd::mtx_trylock;
using freebsd::mtx_owned;
using freebsd::DELAY;
using freebsd::panic;
using freebsd::cv_init;
using freebsd::cv_destroy;
using freebsd::cv_wait_sig;
using freebsd::ifmedia_init;
using freebsd::ifmedia_add;
using freebsd::ifmedia_set;
using freebsd::ifmedia_ioctl;

#endif
