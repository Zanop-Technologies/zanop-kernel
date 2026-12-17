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
#include "../atomic.hpp"
#include "../byteorder.hpp"
#include "../errno.hpp"
#include "../forward.hpp"
#include "../time.hpp"
#include "../mbuf.hpp"
#include "../ifmedia.hpp"
#include "../ifnet.hpp"
#include "../net_proto.hpp"
#include "../eventhandler.hpp"
#include "../libkern.hpp"
#include "../queue.hpp"
#include "../buf_ring.hpp"
#include "../tcp_lro.hpp"
#include "../pcireg.hpp"
#include "../device.hpp"
#include "../ifset.hpp"
#include "../in_cksum.hpp"
#include "../bus_dma.hpp"
#include "../device_glue.hpp"
#include "../module.hpp"
#include "../taskqueue.hpp"
#include "../dma_phys.hpp"
#include "../sglist.hpp"
#include "../sbuf.hpp"
#include "../uma.hpp"

using namespace freebsd;   // upstream drivers expect these names at global scope

#ifndef NULL
#define NULL 0
#endif

#endif
