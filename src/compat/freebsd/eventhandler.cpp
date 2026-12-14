// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- FreeBSD network-driver compatibility layer (see
// LICENSES/exempt/BSD-drivers-exception.txt). Original to Zanop; may be
// redistributed under BSD-3-Clause instead of the kernel's AGPL-3.0.

#include "eventhandler.hpp"
#include "malloc.hpp"

namespace freebsd {

namespace {
struct eventhandler_entry* g_head = nullptr;

bool same(const char* a, const char* b) {
    while (*a != '\0' && *a == *b) { ++a; ++b; }
    return *a == *b;
}
} // anonymous namespace

eventhandler_tag eventhandler_register(const char* name, void* fn, void* arg, int priority) {
    auto* e = static_cast<struct eventhandler_entry*>(malloc(sizeof(struct eventhandler_entry), nullptr, M_NOWAIT));
    if (e == nullptr) return nullptr;
    e->next = nullptr;
    e->name = name;
    e->fn = fn;
    e->arg = arg;
    e->priority = priority;

    // Sorted by priority; after existing entries of the same priority.
    struct eventhandler_entry** link = &g_head;
    while (*link != nullptr && !((*link)->priority > priority && same((*link)->name, name))) {
        link = &(*link)->next;
    }
    e->next = *link;
    *link = e;
    return e;
}

void eventhandler_deregister(eventhandler_tag tag) {
    if (tag == nullptr) return;
    for (struct eventhandler_entry** link = &g_head; *link != nullptr; link = &(*link)->next) {
        if (*link == tag) {
            *link = tag->next;
            free(tag, nullptr);
            return;
        }
    }
}

eventhandler_tag eventhandler_next(const char* name, eventhandler_tag prev) {
    for (struct eventhandler_entry* e = prev ? prev->next : g_head; e != nullptr; e = e->next) {
        if (same(e->name, name)) return e;
    }
    return nullptr;
}

} // namespace freebsd
