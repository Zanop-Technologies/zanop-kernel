// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Force-included when building the unmodified if_vtnet.c as C++ (see the
// Makefile). It runs after the compat headers are in, so the two C-isms below
// cannot disturb them:
//  - virtio_net.h names a struct member `class`, a C++ keyword;
//  - if_vtnet.c registers vtnet on both virtio_mmio and virtio_pci. Only the
//    PCI transport exists here, so the virtio_mmio line must not register a
//    second function with the same name.
#include "zanop_freebsd.h"
#include "virtio_if.h"
#include "virtio_bus_if.h"
#include <net/if_media.h>
#include <net/if_vlan_var.h>
#include <netinet/in_systm.h>
#include <netinet/ip.h>
#include <netinet/ip6.h>
#include <netinet/tcp.h>
#include <netinet/udp.h>
#include <net/ethernet.h>
#include <net/bpf.h>
#include <sys/random.h>
#include <sys/taskqueue.h>
#include <sys/smp.h>
#include <machine/smp.h>
#include <vm/uma.h>


#define class class_

#undef DRIVER_MODULE
#define DRIVER_MODULE(name, bus, driver, devclass, evh, arg) \
    ZANOP_DRIVER_MODULE_##bus(name, bus, driver, devclass, evh, arg)
#define ZANOP_DRIVER_MODULE_virtio_pci(name, bus, driver, devclass, evh, arg) \
    ZANOP_DRIVER_MODULE_REAL(name, bus, driver, devclass, evh, arg)
#define ZANOP_DRIVER_MODULE_virtio_mmio(name, bus, driver, devclass, evh, arg) \
    struct zanop_unused_##name##_##bus
