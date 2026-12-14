// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- FreeBSD network-driver compatibility layer (see
// LICENSES/exempt/BSD-drivers-exception.txt). Original to Zanop; may be
// redistributed under BSD-3-Clause instead of the kernel's AGPL-3.0.

#ifndef COMPAT_FREEBSD_EVENTHANDLER_HPP
#define COMPAT_FREEBSD_EVENTHANDLER_HPP

// <sys/eventhandler.h>: named event lists. FreeBSD NIC drivers register for
// vlan_config / vlan_unconfig so they can keep a VLAN filter table in step
// with the vlan(4) interfaces on top of them.
//
//   tag = EVENTHANDLER_REGISTER(vlan_config, fn, arg, EVENTHANDLER_PRI_FIRST);
//   EVENTHANDLER_INVOKE(vlan_config, ifp, vtag);
//   EVENTHANDLER_DEREGISTER(vlan_config, tag);
//
// Handlers run in priority order (lowest value first), registration order
// within a priority.

#include "types.hpp"
#include "forward.hpp"

#define EVENTHANDLER_PRI_FIRST 0
#define EVENTHANDLER_PRI_ANY   10000
#define EVENTHANDLER_PRI_LAST  20000

struct eventhandler_entry {
    struct eventhandler_entry* next;
    const char*  name;
    void*        fn;
    void*        arg;
    int          priority;
};
typedef struct eventhandler_entry* eventhandler_tag;

namespace freebsd {
eventhandler_tag eventhandler_register(const char* name, void* fn, void* arg, int priority);
void eventhandler_deregister(eventhandler_tag tag);
// Iterate the handlers of one event: pass nullptr to start.
eventhandler_tag eventhandler_next(const char* name, eventhandler_tag prev);
} // namespace freebsd

using freebsd::eventhandler_register;
using freebsd::eventhandler_deregister;
using freebsd::eventhandler_next;

// Handler signatures, one per event name (EVENTHANDLER_INVOKE casts to them).
typedef void (*vlan_config_fn)(void*, struct ifnet*, uint16_t);
typedef void (*vlan_unconfig_fn)(void*, struct ifnet*, uint16_t);

#define EVENTHANDLER_REGISTER(name, func, arg, priority) \
    eventhandler_register(#name, reinterpret_cast<void*>(func), (arg), (priority))
#define EVENTHANDLER_DEREGISTER(name, tag) \
    eventhandler_deregister(tag)
#define EVENTHANDLER_INVOKE(name, ...) \
    do { \
        for (eventhandler_tag _eh = eventhandler_next(#name, nullptr); _eh != nullptr; \
             _eh = eventhandler_next(#name, _eh)) \
            reinterpret_cast<name##_fn>(_eh->fn)(_eh->arg, ##__VA_ARGS__); \
    } while (0)

#endif
