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

namespace freebsd {

struct sysctl_oid;
struct sysctl_ctx_list;
struct sysctl_req;
typedef struct sysctl_oid* sysctl_oid_t;
typedef struct sysctl_req* sysctl_req_t;

struct sysctl_oid {
    const char* oid_name;
    int         oid_kind;
    void*       oid_arg1;
    int         oid_arg2;
    const char* oid_descr;
};

// Provided by sysctl.cpp. Formats to the serial console, like FreeBSD's
// kernel printf(): writes to the console, not to user output buffers.
int printf(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

// Just one sysctl context: everything lives in the default tree.
sysctl_ctx_list* sysctl_ctx_init(struct sysctl_ctx_list* ctx);

} // namespace freebsd

using freebsd::printf;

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
    static struct sysctl_oid sysctl_node_##name = { #name, access, 0, nbr, descr }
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

// TUNABLE_*: keep the compiled default; no loader to override it.
#define TUNABLE_INT(name, var)    ((void)(name), (void)(var))
#define TUNABLE_STR(name, var, len) ((void)(name), (void)(var), (void)(len))
#define TUNABLE_ULONG(name, var)  ((void)(name), (void)(var))
#define TUNABLE_U64(name, var)    ((void)(name), (void)(var))

// The handler-type typedefs are only referenced by SYSCTL_PROC bodies.
typedef int (*sysctl_handler_t)(struct sysctl_oid*, void*, struct sysctl_req*);
#define SYSCTL_HANDLER_ARGS struct sysctl_oid* oidp, void* arg1 __unused, struct sysctl_req* req __unused

#endif
