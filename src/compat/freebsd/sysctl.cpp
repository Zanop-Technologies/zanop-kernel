// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- FreeBSD network-driver compatibility layer (see
// LICENSES/exempt/BSD-drivers-exception.txt). Original to Zanop; may be
// redistributed under BSD-3-Clause instead of the kernel's AGPL-3.0.

// A small sysctl tree: nodes and integer leaves that a driver registers at
// attach time (SYSCTL_ADD_*), so counters and tunables are visible by name.
// There is no sysctl(2) syscall behind it; the stage that wires a driver in
// can walk the tree with sysctl_find_oid() and read an oid with its handler.

#include "sysctl.hpp"
#include "malloc.hpp"

namespace freebsd {

int sysctl_ctx_init(struct sysctl_ctx_list* ctx) {
    if (ctx == nullptr) return 22;
    ctx->head = nullptr;
    return 0;
}

// Remove every oid the context added (leaves first, as they were added after
// their parents): unlink from the parent list and free.
int sysctl_ctx_free(struct sysctl_ctx_list* ctx) {
    if (ctx == nullptr) return 22;
    for (struct sysctl_oid* o = ctx->head; o != nullptr; ) {
        struct sysctl_oid* next = o->oid_ctx_next;
        if (o->oid_parent != nullptr) {
            for (struct sysctl_oid** link = &o->oid_parent->first; *link != nullptr; link = &(*link)->oid_next) {
                if (*link == o) { *link = o->oid_next; break; }
            }
        }
        free(o, nullptr);
        o = next;
    }
    ctx->head = nullptr;
    return 0;
}

struct sysctl_oid* sysctl_add_oid(struct sysctl_ctx_list* ctx, struct sysctl_oid_list* parent,
                                  int, const char* name, int kind, void* arg1, int arg2,
                                  int (*handler)(struct sysctl_oid*, void*, int, struct sysctl_req*),
                                  const char*, const char* descr) {
    if (parent == nullptr || name == nullptr) return nullptr;
    auto* o = static_cast<struct sysctl_oid*>(malloc(sizeof(struct sysctl_oid), nullptr, M_NOWAIT));
    if (o == nullptr) return nullptr;
    __builtin_memset(o, 0, sizeof(*o));
    o->oid_name = name;
    o->oid_kind = kind;
    o->oid_arg1 = arg1;
    o->oid_arg2 = arg2;
    o->oid_descr = descr;
    o->oid_handler = handler;
    o->oid_parent = parent;
    if (ctx != nullptr) { o->oid_ctx_next = ctx->head; ctx->head = o; }

    struct sysctl_oid** link = &parent->first;
    while (*link != nullptr) link = &(*link)->oid_next;
    *link = o;
    return o;
}

struct sysctl_oid* sysctl_find_oid(struct sysctl_oid_list* parent, const char* name) {
    if (parent == nullptr || name == nullptr) return nullptr;
    for (struct sysctl_oid* o = parent->first; o != nullptr; o = o->oid_next) {
        const char* a = o->oid_name;
        const char* b = name;
        while (*a != '\0' && *a == *b) { ++a; ++b; }
        if (*a == *b) return o;
    }
    return nullptr;
}

namespace {
int handle_value(void* arg1, size_t size, struct sysctl_req* req) {
    if (arg1 == nullptr || req == nullptr) return 22;
    if (req->oldptr != nullptr) {
        if (req->oldlen < size) return 12;           // ENOMEM: buffer too small
        __builtin_memcpy(req->oldptr, arg1, size);
        req->oldidx = size;
    }
    if (req->newptr != nullptr) {
        if (req->newlen != size) return 22;          // EINVAL
        __builtin_memcpy(arg1, req->newptr, size);
        req->newidx = size;
    }
    return 0;
}
} // anonymous namespace

int sysctl_handle_int(struct sysctl_oid* oid, void* arg1, int arg2, struct sysctl_req* req) {
    // As in FreeBSD: arg1 points at the int, or arg2 holds the value itself.
    int constant = arg2;
    if (arg1 == nullptr && oid != nullptr) arg1 = oid->oid_arg1 ? oid->oid_arg1 : &constant;
    return handle_value(arg1, sizeof(int), req);
}

int sysctl_handle_long(struct sysctl_oid*, void* arg1, int, struct sysctl_req* req) {
    return handle_value(arg1, sizeof(long), req);
}

int sysctl_handle_64(struct sysctl_oid*, void* arg1, int, struct sysctl_req* req) {
    return handle_value(arg1, sizeof(uint64_t), req);
}

} // namespace freebsd
