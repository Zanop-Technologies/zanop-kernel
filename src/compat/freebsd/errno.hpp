// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- FreeBSD network-driver compatibility layer (see
// LICENSES/exempt/BSD-drivers-exception.txt). Original to Zanop; may be
// redistributed under BSD-3-Clause instead of the kernel's AGPL-3.0.

#ifndef COMPAT_FREEBSD_ERRNO_HPP
#define COMPAT_FREEBSD_ERRNO_HPP

// FreeBSD errno numbering, needed by NIC drivers that return -ENXIO from
// attach(), -EAGAIN from transmit, -ENOBUFS from mbuf allocation, etc.
//
// Zanop's kernel does not keep a per-thread errno; the values are constants
// and the driver-facing functions return the negative form directly (the
// standard FreeBSD kernel convention: ENOBUFS == 0 error on mbuf_get).

#include "types.hpp"

namespace freebsd {
namespace errno_ns {

constexpr int EPERM    = 1;
constexpr int ENOENT   = 2;
constexpr int EIO      = 5;
constexpr int ENXIO    = 6;
constexpr int E2BIG    = 7;
constexpr int EBADF    = 9;
constexpr int EAGAIN   = 11;
constexpr int EWOULDBLOCK = EAGAIN;
constexpr int ENOMEM   = 12;
constexpr int EACCES   = 13;
constexpr int EFAULT   = 14;
constexpr int EBUSY    = 16;
constexpr int EEXIST   = 17;
constexpr int ENODEV   = 19;
constexpr int ENOTDIR  = 20;
constexpr int EISDIR   = 21;
constexpr int EINVAL   = 22;
constexpr int ENETDOWN = 50;
constexpr int ENFILE   = 23;
constexpr int EMFILE   = 24;
constexpr int EFBIG    = 27;
constexpr int EMSGSIZE = 40;
constexpr int EALREADY = 37;
constexpr int ENOSPC   = 28;
constexpr int ESPIPE   = 29;
constexpr int EROFS    = 30;
constexpr int EPIPE    = 32;
constexpr int EDOM     = 33;
constexpr int ERANGE   = 34;
constexpr int EDEADLK  = 45;
constexpr int ENOLCK   = 46;
constexpr int ENOSYS   = 78;
constexpr int EINTR    = 4;
constexpr int ENOTSUP  = 45;
constexpr int ETIMEDOUT = 60;
// ENOBUFS is 55, EOPNOTSUPP shares slot 45 on FreeBSD -- see below.
constexpr int ENOBUFS  = 55;
constexpr int ENETRESET = 52;
constexpr int EOPNOTSUPP = ENOTSUP;

} // namespace errno_ns
} // namespace freebsd

using namespace freebsd::errno_ns;

#endif
