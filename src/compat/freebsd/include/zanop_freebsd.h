// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- include shims for unmodified FreeBSD driver sources.
//
// Upstream drivers say #include <sys/param.h>, <machine/bus.h>, ... . This
// directory is put on the include path for those files only; every header
// in it forwards to the compat layer one level up, so the driver source
// itself needs no edits. Shared umbrella for the shims.
#ifndef ZANOP_FREEBSD_SHIM_H
#define ZANOP_FREEBSD_SHIM_H

#include "../types.hpp"
#include "../malloc.hpp"
#include "../kernel.hpp"
#include "../bus.hpp"
#include "../sysctl.hpp"

#ifndef NULL
#define NULL 0
#endif

#endif
