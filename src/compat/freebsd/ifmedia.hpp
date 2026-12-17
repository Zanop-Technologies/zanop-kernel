// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- FreeBSD network-driver compatibility layer (see
// LICENSES/exempt/BSD-drivers-exception.txt). Original to Zanop; may be
// redistributed under BSD-3-Clause instead of the kernel's AGPL-3.0.

#ifndef COMPAT_FREEBSD_IFMEDIA_HPP
#define COMPAT_FREEBSD_IFMEDIA_HPP

// <net/if_media.h>: media words, the ifmedia entry list, and the
// ifmediareq the SIOCGIFMEDIA ioctl fills in. Values follow FreeBSD 11.

#include "types.hpp"

// Media word layout: [31:28] instance, [27:20] global options,
// [19:16] type options, [7:5] network type, [4:0] subtype.
#define IFM_NMASK   0x000000e0
#define IFM_TMASK   0x0000001f
#define IFM_IMASK   0xf0000000
#define IFM_ISHIFT  28
#define IFM_OMASK   0x0000ff00
#define IFM_GMASK   0x0ff00000

#define IFM_TYPE(x)    ((x) & IFM_NMASK)
#define IFM_SUBTYPE(x) ((x) & IFM_TMASK)
#define IFM_TYPE_OPTIONS(x) ((x) & IFM_OMASK)
#define IFM_INST(x)    (((x) & IFM_IMASK) >> IFM_ISHIFT)

#define IFM_ETHER   0x00000020

#define IFM_AUTO    0
#define IFM_MANUAL  1
#define IFM_NONE    2

#define IFM_10_T    3
#define IFM_10_2    4
#define IFM_10_5    5
#define IFM_100_TX  6
#define IFM_100_FX  7
#define IFM_100_T4  8
#define IFM_100_VG  9
#define IFM_10G_T   26     // 10GBASE-T (FreeBSD 11: IFM_ETHER subtype 26)
#define IFM_100_T2  10
#define IFM_1000_SX 11
#define IFM_2500_SX 33
#define IFM_10_STP  12
#define IFM_10_FL   13
#define IFM_1000_LX 14
#define IFM_1000_CX 15
#define IFM_1000_T  16

#define IFM_FDX     0x00100000
#define IFM_HDX     0x00200000
#define IFM_FLOW    0x00400000
#define IFM_FLAG0   0x01000000
#define IFM_FLAG1   0x02000000
#define IFM_FLAG2   0x04000000
#define IFM_LOOP    0x08000000

// ifm_status
#define IFM_AVALID  0x00000001
#define IFM_ACTIVE  0x00000002

struct ifnet;

struct ifmediareq {
    char  ifm_name[16];
    int   ifm_current;
    int   ifm_mask;
    int   ifm_status;
    int   ifm_active;
    int   ifm_count;
    int*  ifm_ulist;
};

typedef int  (*ifm_change_cb_t)(struct ifnet* ifp);
typedef void (*ifm_stat_cb_t)(struct ifnet* ifp, struct ifmediareq* req);

struct ifmedia_entry {
    struct ifmedia_entry* ifm_next;
    int   ifm_media;
    int   ifm_data;
    void* ifm_aux;
};

struct ifmedia {
    int   ifm_mask;
    int   ifm_media;                    // current selection
    struct ifmedia_entry* ifm_cur;
    struct ifmedia_entry* ifm_list;     // singly linked, insertion order
    ifm_change_cb_t ifm_change;
    ifm_stat_cb_t   ifm_status;
};

struct ifreq;

namespace freebsd {

void ifmedia_init(struct ifmedia* ifm, int dontcare_mask,
                  ifm_change_cb_t change_callback,
                  ifm_stat_cb_t status_callback);
void ifmedia_removeall(struct ifmedia* ifm);
void ifmedia_add(struct ifmedia* ifm, int mword, int data, void* aux);
void ifmedia_set(struct ifmedia* ifm, int mword);
int  ifmedia_ioctl(struct ifnet* ifp, struct ifreq* ifr,
                   struct ifmedia* ifm, unsigned long cmd);
struct ifmedia_entry* ifmedia_match(struct ifmedia* ifm, int target, int mask);

} // namespace freebsd

using freebsd::ifmedia_init;
using freebsd::ifmedia_removeall;
using freebsd::ifmedia_add;
using freebsd::ifmedia_set;
using freebsd::ifmedia_ioctl;
using freebsd::ifmedia_match;

#endif
