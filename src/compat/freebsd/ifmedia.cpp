// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- FreeBSD network-driver compatibility layer (see
// LICENSES/exempt/BSD-drivers-exception.txt). Original to Zanop; may be
// redistributed under BSD-3-Clause instead of the kernel's AGPL-3.0.

// ifmedia: the list of media a driver supports and the SIOCSIFMEDIA /
// SIOCGIFMEDIA ioctls over it (FreeBSD net/if_media.c).

#include "ifmedia.hpp"
#include "ifnet.hpp"
#include "ifset.hpp"
#include "errno.hpp"
#include "malloc.hpp"

namespace freebsd {

void ifmedia_init(struct ifmedia* ifm, int dontcare_mask,
                  ifm_change_cb_t change_callback, ifm_stat_cb_t status_callback) {
    ifm->ifm_mask   = dontcare_mask;
    ifm->ifm_media  = IFM_NONE;
    ifm->ifm_cur    = nullptr;
    ifm->ifm_list   = nullptr;
    ifm->ifm_change = change_callback;
    ifm->ifm_status = status_callback;
}

void ifmedia_removeall(struct ifmedia* ifm) {
    struct ifmedia_entry* e = ifm->ifm_list;
    while (e != nullptr) {
        struct ifmedia_entry* next = e->ifm_next;
        free(e, nullptr);
        e = next;
    }
    ifm->ifm_list  = nullptr;
    ifm->ifm_cur   = nullptr;
    ifm->ifm_media = IFM_NONE;
}

struct ifmedia_entry* ifmedia_match(struct ifmedia* ifm, int target, int mask) {
    for (struct ifmedia_entry* e = ifm->ifm_list; e != nullptr; e = e->ifm_next) {
        if ((e->ifm_media & mask) == (target & mask)) return e;
    }
    return nullptr;
}

void ifmedia_add(struct ifmedia* ifm, int mword, int data, void* aux) {
    // The same media word twice is a driver bug (FreeBSD panics); keep the
    // first entry.
    if (ifmedia_match(ifm, mword, ~0) != nullptr) return;

    auto* e = static_cast<struct ifmedia_entry*>(malloc(sizeof(struct ifmedia_entry), nullptr, M_NOWAIT));
    if (e == nullptr) return;
    e->ifm_next  = nullptr;
    e->ifm_media = mword;
    e->ifm_data  = data;
    e->ifm_aux   = aux;

    struct ifmedia_entry** link = &ifm->ifm_list;
    while (*link != nullptr) link = &(*link)->ifm_next;
    *link = e;
}

void ifmedia_set(struct ifmedia* ifm, int target) {
    // The "dont care" mask lets the instance bits differ.
    struct ifmedia_entry* match = ifmedia_match(ifm, target, ~ifm->ifm_mask);
    if (match == nullptr) return;   // FreeBSD panics; nothing sensible to do here
    ifm->ifm_cur   = match;
    ifm->ifm_media = match->ifm_media;
}

int ifmedia_ioctl(struct ifnet* ifp, struct ifreq* ifr, struct ifmedia* ifm,
                  unsigned long cmd) {
    if (ifp == nullptr || ifr == nullptr || ifm == nullptr) return EINVAL;

    switch (cmd) {
    case SIOCSIFMEDIA: {
        const int newmedia = ifr->ifr_media;
        struct ifmedia_entry* match = ifmedia_match(ifm, newmedia, ~ifm->ifm_mask);
        if (match == nullptr) return EINVAL;

        struct ifmedia_entry* old_cur = ifm->ifm_cur;
        const int old_media = ifm->ifm_media;
        ifm->ifm_cur   = match;
        ifm->ifm_media = newmedia;
        int error = 0;
        if (ifm->ifm_change != nullptr) error = ifm->ifm_change(ifp);
        if (error != 0 && error != ENETRESET) {
            ifm->ifm_cur   = old_cur;
            ifm->ifm_media = old_media;
        }
        return error;
    }
    case SIOCGIFMEDIA: {
        auto* ifmr = reinterpret_cast<struct ifmediareq*>(ifr);
        const int cur = ifm->ifm_cur != nullptr ? ifm->ifm_cur->ifm_media : IFM_NONE;
        ifmr->ifm_current = cur;
        ifmr->ifm_active  = cur;
        ifmr->ifm_mask    = ifm->ifm_mask;
        ifmr->ifm_status  = 0;
        if (ifm->ifm_status != nullptr) ifm->ifm_status(ifp, ifmr);

        int total = 0;
        for (struct ifmedia_entry* e = ifm->ifm_list; e != nullptr; e = e->ifm_next) {
            if (ifmr->ifm_ulist != nullptr && total < ifmr->ifm_count) {
                ifmr->ifm_ulist[total] = e->ifm_media;
            }
            ++total;
        }
        ifmr->ifm_count = total;
        return 0;
    }
    default:
        return EINVAL;
    }
}

} // namespace freebsd
