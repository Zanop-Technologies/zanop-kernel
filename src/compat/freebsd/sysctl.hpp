// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- FreeBSD network-driver compatibility layer (see
// LICENSES/exempt/BSD-drivers-exception.txt). Original to Zanop; may be
// redistributed under BSD-3-Clause instead of the kernel's AGPL-3.0.

#ifndef COMPAT_FREEBSD_SYSCTL_HPP
#define COMPAT_FREEBSD_SYSCTL_HPP

// <sys/sysctl.h> and <sys/systm.h> surface used by FreeBSD NIC drivers.
//
// Drivers are littered with tunables:
//     static int em_tx_abs_int_delay = 66;
//     TUNABLE_INT("hw.em.tx_abs_int_delay", &em_tx_abs_int_delay);
//     SYSCTL_INT(_hw_em, OID_AUTO, tx_abs_int_delay, CTLFLAG_RDTUN,
//                &em_tx_abs_int_delay, 0, "...");
// and with printf-style diagnostics. Neither needs a real registry in
// Zanop: the tunables keep their defaults and the SYSCTL_* macros compile to
// no-ops. printf() is routed to the serial console.

#include "types.hpp"

// The oid/ctx/req structures are at global scope, as in FreeBSD: drivers name
// them as `struct sysctl_oid *` and through SYSCTL_HANDLER_ARGS.
struct sysctl_oid;
struct sysctl_oid_list { struct sysctl_oid* first; };

struct sysctl_oid {
    const char* oid_name;
    int         oid_kind;
    void*       oid_arg1;
    int         oid_arg2;
    const char* oid_descr;
    int       (*oid_handler)(struct sysctl_oid*, void*, int, struct sysctl_req*);
    struct sysctl_oid_list oid_children;
    struct sysctl_oid*     oid_next;
    struct sysctl_oid_list* oid_parent;    // list this oid is linked in
    struct sysctl_oid*     oid_ctx_next;   // next oid added through the same context
};
typedef struct sysctl_oid* sysctl_oid_t;

struct sysctl_ctx_list { struct sysctl_oid* head; };

struct sysctl_req {
    void*  oldptr;      // where a read stores the value (NULL: size query only)
    size_t oldlen;
    size_t oldidx;
    void*  newptr;      // the value a write supplies (NULL: read)
    size_t newlen;
    size_t newidx;
};
typedef struct sysctl_req* sysctl_req_t;

namespace freebsd {

// Provided by sysctl.cpp. Formats to the serial console, like FreeBSD's
// kernel printf(): writes to the console, not to user output buffers.
int printf(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

// Contexts own the oids a driver adds at attach time.
int sysctl_ctx_init(struct sysctl_ctx_list* ctx);
int sysctl_ctx_free(struct sysctl_ctx_list* ctx);

// Add a node or leaf below `parent` (a node's oid_children). Returns the new
// oid, or NULL.
struct sysctl_oid* sysctl_add_oid(struct sysctl_ctx_list* ctx, struct sysctl_oid_list* parent,
                                  int nbr, const char* name, int kind, void* arg1, int arg2,
                                  int (*handler)(struct sysctl_oid*, void*, int, struct sysctl_req*),
                                  const char* fmt, const char* descr);
struct sysctl_oid* sysctl_find_oid(struct sysctl_oid_list* parent, const char* name);

// Handlers for plain integers (FreeBSD's sysctl_handle_int and friends):
// copy the value out when oldptr is set, in when newptr is set.
int sysctl_handle_int(struct sysctl_oid* oidp, void* arg1, int arg2, struct sysctl_req* req);
int sysctl_handle_long(struct sysctl_oid* oidp, void* arg1, int arg2, struct sysctl_req* req);
int sysctl_handle_64(struct sysctl_oid* oidp, void* arg1, int arg2, struct sysctl_req* req);

} // namespace freebsd

using freebsd::printf;
using freebsd::sysctl_ctx_init;
using freebsd::sysctl_ctx_free;
using freebsd::sysctl_add_oid;
using freebsd::sysctl_find_oid;
using freebsd::sysctl_handle_int;
using freebsd::sysctl_handle_long;
using freebsd::sysctl_handle_64;

// SYSCTL kinds (only the flag names drivers reference are needed).
#define CTLFLAG_RD      0x80000000
#define CTLFLAG_WR      0x40000000
#define CTLFLAG_RW      (CTLFLAG_RD | CTLFLAG_WR)
#define CTLFLAG_RDTUN   0x00000002
#define CTLFLAG_RWTUN   0x00000003
#define CTLFLAG_MPSAFE  0x00040000
#define CTLFLAG_NOFETCH 0x10000000
#define OID_AUTO        (-1)

#define SYSCTL_NODE(parent, nbr, name, access, handler, descr) \
    struct sysctl_oid sysctl_node_##name __attribute__((unused)) = { #name, access, 0, nbr, descr }
#define SYSCTL_INT(parent, nbr, name, access, ptr, val, descr) \
    static struct sysctl_oid sysctl_int_##name = { #name, access, (void*)(ptr), val, descr }
#define SYSCTL_UINT(parent, nbr, name, access, ptr, val, descr) \
    static struct sysctl_oid sysctl_uint_##name = { #name, access, (void*)(ptr), val, descr }
#define SYSCTL_LONG(parent, nbr, name, access, ptr, val, descr) \
    static struct sysctl_oid sysctl_long_##name = { #name, access, (void*)(ptr), val, descr }
#define SYSCTL_STRING(parent, nbr, name, access, arg, len, descr) \
    static struct sysctl_oid sysctl_string_##name = { #name, access, (void*)(arg), len, descr }
#define SYSCTL_PROC(parent, nbr, name, access, ptr, arg, handler, fmt, descr) \
    static struct sysctl_oid sysctl_proc_##name = { #name, access, (void*)(ptr), arg, descr }
#define SYSCTL_QUAD(parent, nbr, name, access, ptr, val, descr) \
    static struct sysctl_oid sysctl_quad_##name = { #name, access, (void*)(ptr), val, descr }

// CTLTYPE_* (the low nibble of the oid kind).
#define CTLTYPE         0xf
#define CTLTYPE_NODE    1
#define CTLTYPE_INT     2
#define CTLTYPE_STRING  3
#define CTLTYPE_S64     4
#define CTLTYPE_QUAD    CTLTYPE_S64
#define CTLTYPE_OPAQUE  5
#define CTLTYPE_STRUCT  CTLTYPE_OPAQUE
#define CTLTYPE_UINT    6
#define CTLTYPE_LONG    7
#define CTLTYPE_ULONG   8
#define CTLTYPE_U64     9

#define SYSCTL_CHILDREN(oid_ptr) (&(oid_ptr)->oid_children)
#define SYSCTL_STATIC_CHILDREN(oid_name) (nullptr)

// Run-time registration (called while a driver attaches).
#define SYSCTL_ADD_NODE(ctx, parent, nbr, name, access, handler, descr) \
    sysctl_add_oid((ctx), (parent), (nbr), (name), CTLTYPE_NODE | (access), \
                   nullptr, 0, nullptr, "N", (descr))
#define SYSCTL_ADD_INT(ctx, parent, nbr, name, access, ptr, val, descr) \
    sysctl_add_oid((ctx), (parent), (nbr), (name), CTLTYPE_INT | (access), \
                   (void*)(ptr), (val), sysctl_handle_int, "I", (descr))
#define SYSCTL_ADD_UINT(ctx, parent, nbr, name, access, ptr, val, descr) \
    sysctl_add_oid((ctx), (parent), (nbr), (name), CTLTYPE_UINT | (access), \
                   (void*)(ptr), (val), sysctl_handle_int, "IU", (descr))
#define SYSCTL_ADD_LONG(ctx, parent, nbr, name, access, ptr, descr) \
    sysctl_add_oid((ctx), (parent), (nbr), (name), CTLTYPE_LONG | (access), \
                   (void*)(ptr), 0, sysctl_handle_long, "L", (descr))
#define SYSCTL_ADD_ULONG(ctx, parent, nbr, name, access, ptr, descr) \
    sysctl_add_oid((ctx), (parent), (nbr), (name), CTLTYPE_ULONG | (access), \
                   (void*)(ptr), 0, sysctl_handle_long, "LU", (descr))
#define SYSCTL_ADD_QUAD(ctx, parent, nbr, name, access, ptr, descr) \
    sysctl_add_oid((ctx), (parent), (nbr), (name), CTLTYPE_S64 | (access), \
                   (void*)(ptr), 0, sysctl_handle_64, "Q", (descr))
#define SYSCTL_ADD_UQUAD(ctx, parent, nbr, name, access, ptr, descr) \
    sysctl_add_oid((ctx), (parent), (nbr), (name), CTLTYPE_U64 | (access), \
                   (void*)(ptr), 0, sysctl_handle_64, "QU", (descr))
#define SYSCTL_ADD_U64(ctx, parent, nbr, name, access, ptr, val, descr) \
    SYSCTL_ADD_UQUAD(ctx, parent, nbr, name, access, ptr, descr)
#define SYSCTL_ADD_PROC(ctx, parent, nbr, name, access, arg1, arg2, handler, fmt, descr) \
    sysctl_add_oid((ctx), (parent), (nbr), (name), (access), \
                   (void*)(arg1), (arg2), (handler), (fmt), (descr))

// TUNABLE_*: keep the compiled default; no loader to override it.
// These are used at file scope by some drivers (if_lem), so they expand to a
// declaration, not an expression.
// TUNABLE_INT_FETCH(): no loader, so the default stays; returns 0 (not found).
#define TUNABLE_INT_FETCH(name, ptr) ((void)(name), (void)(ptr), 0)
#define TUNABLE_INT(name, var)    static_assert(sizeof(name) != 0 && sizeof(var) != 0, "tunable")
#define TUNABLE_STR(name, var, len) static_assert(sizeof(name) != 0 && sizeof(var) != 0, "tunable")
#define TUNABLE_ULONG(name, var)  static_assert(sizeof(name) != 0 && sizeof(var) != 0, "tunable")
#define TUNABLE_U64(name, var)    static_assert(sizeof(name) != 0 && sizeof(var) != 0, "tunable")

// The handler-type typedefs are only referenced by SYSCTL_PROC bodies.
typedef int (*sysctl_handler_t)(struct sysctl_oid*, void*, int, struct sysctl_req*);
#define SYSCTL_HANDLER_ARGS struct sysctl_oid* oidp __unused, void* arg1 __unused, int arg2 __unused, struct sysctl_req* req __unused

#endif
