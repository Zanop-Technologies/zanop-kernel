// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Include shim: <sys/cdefs.h>. FreeBSD ident strings carry no meaning here.
#ifndef ZANOP_SYS_CDEFS_H
#define ZANOP_SYS_CDEFS_H
#define __FBSDID(s) static_assert(true, "fbsdid")
#define __CONCAT1(x, y) x ## y
#define __CONCAT(x, y)  __CONCAT1(x, y)
#endif
