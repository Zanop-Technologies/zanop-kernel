// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- FreeBSD network-driver compatibility layer (see
// LICENSES/exempt/BSD-drivers-exception.txt). Original to Zanop; may be
// redistributed under BSD-3-Clause instead of the kernel's AGPL-3.0.

#ifndef COMPAT_FREEBSD_BUS_HPP
#define COMPAT_FREEBSD_BUS_HPP

// <sys/bus.h> PCI/BAR/resource and interrupt-registration surface for
// FreeBSD NIC drivers, mapped onto Zanop's PCI configuration-space access,
// identity-mapped MMIO windows and the PIC.
//
// The Intel drivers follow one shape:
//   em_attach():
//     em_hardware_init(scar)                 -> BAR0, MAC, reset
//     bus_allocate_msix() / bus_setup_intr() -> interrupt wiring
//     if_attach_ifp()                        -> visible to the NET stack
//   em_detach():
//     bus_teardown_intr(); if_detach_ifp()   -> stops the interface
//
// All of that is provided by this layer. The functions forward to
// Arch::PIC for interrupts and to the NIC registry (src/net/nic.hpp) for
// link status.

#include "types.hpp"

// Interrupt classes: virtio_setup_intr() takes one, so it has to be a type.
enum intr_type { INTR_TYPE_NET = 0x0000 };

namespace freebsd {

struct resource {
    const char*  name;
    int          type;      // SYS_RES_IOPORT or SYS_RES_MEMORY
    int          rid;
    void*        mmio;      // identity-mapped BAR base (for SYS_RES_MEMORY)
    uint64_t     start;
    uint64_t     size;
};

struct bus_space_tag { int unused; };
struct bus_space_handle { int unused; };

// bus_space_*: the handle is the identity-mapped address of the BAR (the
// tag is unused), so a register access is a plain volatile load or store.
uint32_t bus_space_read_4(bus_space_tag_t tag, bus_space_handle_t handle, bus_size_t off);
void     bus_space_write_4(bus_space_tag_t tag, bus_space_handle_t handle, bus_size_t off, uint32_t value);
uint16_t bus_space_read_2(bus_space_tag_t tag, bus_space_handle_t handle, bus_size_t off);
void     bus_space_write_2(bus_space_tag_t tag, bus_space_handle_t handle, bus_size_t off, uint16_t value);
uint8_t  bus_space_read_1(bus_space_tag_t tag, bus_space_handle_t handle, bus_size_t off);
void     bus_space_write_1(bus_space_tag_t tag, bus_space_handle_t handle, bus_size_t off, uint8_t value);

// PCI config-space access over ports 0xCF8/0xCFC; `dev` encodes
// (bus << 16) | (slot << 8) | func (see make_device_handle).
uint32_t    pci_read_config(device_t dev, int reg, int width);
void        pci_write_config(device_t dev, int reg, uint32_t val, int width);
bus_addr_t  pci_map_bar(device_t dev, int bar);
// Walks the capability list; returns 0 and sets *offset when found.
int         pci_find_cap(device_t dev, int capability, uint32_t* offset);

// Resource types.
// bus_space tag of an I/O-port resource (a memory resource has tag 0): the
// handle is then a port number and bus_space_* use IN/OUT, not loads/stores.
constexpr bus_space_tag_t BUS_SPACE_PORT_TAG = 1;

constexpr int SYS_RES_IOPORT = 0;
constexpr int SYS_RES_MEMORY = 1;
constexpr int SYS_RES_IRQ    = 2;

} // namespace freebsd

using freebsd::SYS_RES_IOPORT;
using freebsd::SYS_RES_MEMORY;
using freebsd::SYS_RES_IRQ;
using freebsd::bus_space_read_4;
using freebsd::bus_space_write_4;
using freebsd::bus_space_read_2;
using freebsd::bus_space_write_2;
using freebsd::bus_space_read_1;
using freebsd::bus_space_write_1;

// Interrupt handler signature: filter returns FILTER_HANDLED to claim the
// interrupt, thread is the ithread body.
typedef int (*driver_intr_t)(void* arg);
typedef int (*driver_filter_t)(void* arg);

#define FILTER_STRAY   0x01
#define FILTER_HANDLED 0x02
#define FILTER_SCHEDULE_THREAD 0x04
#define INTR_MPSAFE    0x0004

// PCI helper API. Implemented over config space ports 0xCF8/0xCFC.
using freebsd::pci_read_config;
using freebsd::pci_write_config;
using freebsd::pci_map_bar;
using freebsd::pci_find_cap;

#endif
