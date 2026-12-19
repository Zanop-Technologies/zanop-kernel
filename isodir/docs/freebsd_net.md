# FreeBSD Network Driver Compatibility Layer

**Last Updated:** December 7, 2026

**Author:** John Adman

## What this is

A re-hosting surface for FreeBSD kernel network-driver source on Zanop.
FreeBSD network drivers (`if_em.c`, `if_igb.c`, and every iflib-based NIC
driver) are written against the FreeBSD kernel API: `device_t` and the PCI
bus, `ifnet`, `mbuf` chains, `bus_dma` tags, `callout`s, `taskqueue`s and
`SYSCTL` tunables. None of those objects exist in Zanop, so the layer in
`src/compat/freebsd/` provides them, backed by Zanop's own primitives, and
`src/net/nic_bus.cpp` runs the FreeBSD probe/attach sequence at boot.

With this layer in place, a driver written the FreeBSD way attaches through
the same path upstream uses and lands as an ordinary interface in the Zanop
IPv4 stack (ARP, DHCP, ICMP, UDP, TCP keep working unchanged, because the
stack only ever talks to the NIC registry, `src/net/nic.hpp`).

## Layout

| File            | FreeBSD header it stands in for                     | Backing in Zanop                           |
| --------------- | --------------------------------------------------- | ------------------------------------------ |
| `types.hpp`     | `sys/types.h` scalar and handle typedefs            | `src/types.hpp`                            |
| `forward.hpp`   | global forward declarations of `mbuf`/`ifnet`       | n/a (shared tag declarations)              |
| `errno.hpp`     | `sys/errno.h`                                       | constants only                             |
| `byteorder.hpp` | `sys/endian.h`, `machine/endian.h`                  | inline bswap (x86-64 is little-endian)     |
| `sysctl.hpp`    | `sys/sysctl.h` (`SYSCTL_*`, `TUNABLE_*`)            | static descriptors, defaults kept          |
| `malloc.hpp`    | `sys/malloc.h`                                      | `Memory::allocate` / `Memory::deallocate`  |
| `atomic.hpp`    | `machine/atomic.h`                                  | GCC builtins (single-core kernel)          |
| `time.hpp`      | `sys/time.h`, `sys/kernel.h` (`callout`, `hz`)      | software clock driven by `Net::periodic()` |
| `taskqueue.hpp` | `sys/taskqueue.h`                                   | task list run from the stack tick          |
| `bus.hpp`       | `sys/bus.h` (`bus_space_*`, PCI config, intr types) | ports 0xCF8/0xCFC, identity-mapped MMIO    |
| `bus_dma.hpp`   | `sys/bus_dma.h`                                     | identity-mapped kernel heap (phys == virt) |
| `module.hpp`    | `sys/module.h` (`DRIVER_MODULE`, `MODULE_PNP_INFO`) | static driver registry (`nic_bus_probe`)   |
| `kernel.hpp`    | `sys/kernel.h` (`mtx`, `cv`, `ifmedia`)             | no-ops (single-core, no contention)        |
| `mbuf.hpp`      | `sys/mbuf.h`                                        | bounded static packet pool (256 buffers)   |
| `ifnet.hpp`     | `net/if.h`, `net/if_var.h` (`ifnet`, `if_input`)    | NIC registry receive path                  |
| `ifset.hpp`     | `net/ethernet.h`, `sys/sockio.h`, `net/bpf.h`       | constants, no-op BPF taps                  |
| `in_cksum.hpp`  | `netinet/in.h`, `netinet/in_cksum.h`                | real RFC 1071 arithmetic                   |
| `compat.cpp`    | runtime for everything above                        | the implementation                         |

## How a driver uses it

```c
#include <sys/param.h>              // -> compat/freebsd/types.hpp
#include <sys/mbuf.h>               // -> compat/freebsd/mbuf.hpp
#include <net/if_var.h>             // -> compat/freebsd/ifnet.hpp

static int em_probe(device_t dev);  // PCI match
static int em_attach(device_t dev); // program the hardware, if_attach()

DRIVER_MODULE(em, pci, em_driver, em_devclass, 0, 0);
```

`em_probe()` and `em_attach()` are called by `Net::nic_bus_probe()` (from
`Net::init()`) for every PCI device whose vendor/device pair appears in the
driver's id table, exactly as the FreeBSD PCI bus would. Inside attach, the
usual calls all work:

- `if_attach(ifp)` names the interface (`em0`) and publishes it.
- `if_input(ifp, m)` hands a received mbuf up to the stack through the NIC
  registry's per-interface receive queue.
- `if_link_state_change(ifp, LINK_STATE_UP)` reports carrier.
- `malloc(..., M_ZERO|M_WAITOK)`, `bus_dmamem_alloc()`, `in_cksum()`,
  `callout_reset()` and the `SYSCTL_*` tunable macros behave as documented
  in the table above.

## What is intentionally not implemented

- **Interrupts are not registered through `bus_setup_intr()`** — Zanop's
  native drivers own the PIC/IDT wiring (see `src/arch/x86_64/boot.asm`,
  vectors 33/43/44), and the stack is polled from the kernel idle loop.
  `driver_filter_t`/`driver_intr_t` types exist so driver code compiles.
- **No BPF, no socket layer, no `ifconfig`** — `ETHER_BPF_MTAP` and the
  `SIOCSIFADDR`-family ioctls are accepted but the data plane is the NIC
  registry, not a BPF tap or a routing socket.
- **`mtx`/`cv` are uncontended no-ops** — the kernel is single-core and
  interrupt handlers run to completion.
- **mbufs are single-segment, fixed-capacity buffers** — jumbo descriptors
  above `MBUF_DATA_MAX` (2048) are rejected rather than chained.

## Licensing

The layer itself is original to Zanop and is dual-licensed: every file in
`src/compat/freebsd/` carries

    SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception

so it may be redistributed under BSD-3-Clause instead of the kernel's
AGPL-3.0. The `BSD-drivers-exception` (full text in
[`LICENSES/exempt/BSD-drivers-exception.txt`](../../LICENSES/exempt/BSD-drivers-exception.txt),
shipped on the ISO as `licenses/BSD-drivers-exception.txt`) is the hook
that lets actual BSD-project driver sources be brought in later: files
carrying a BSD-family SPDX identifier (BSD-1/2/3/4-Clause, ISC, MIT) or
adapted from a BSD project stay under their original license, keep their
notices, and are not pulled into the kernel's copyleft or its AGPL section
13 network requirement — while the rest of Zanop remains AGPL-3.0.

## Status

- The layer compiles clean under the kernel's freestanding `x86_64-elf`
  target and is linked into both the GUI and `zanop-server.iso` builds.
- The native Intel 82540EM driver (`src/drivers/e1000.cpp`) is published
  into the same registry through an adapter in `src/net/net.cpp`, so the
  shell, ping and DHCP see one interface table regardless of which backend
  attached.

## Ported drivers

| Driver | Source | File | Notes |
|--------|--------|------|-------|
| _none at the moment_ | | | The earlier `rl` (Realtek 8139) port was removed; `if_em` is next. |

### Lessons from the first driver port

- `bus_dmamem_alloc()` takes memory from the kernel heap, which starts at
  100 KiB (it grows, up to 64 MiB) and lives above 4 GiB, so it cannot back a 32-bit DMA ring. The earlier `if_rl` port used static,
  page aligned buffers in the kernel image instead (physical address =
  virtual address minus `0xFFFFFFFF80000000`), like the e1000 driver.
- The graphical desktop does not call `Net::poll()`, so a polled driver only
  sees traffic while something else polls the stack.
- `bus_dma_tag_t` is declared twice (`types.hpp` as an integer, `bus_dma.hpp`
  as a pointer in `namespace freebsd`); drivers must write `freebsd::bus_dma_tag_t`.

### Intel shared code (`e1000_*.c`)

`src/drivers/freebsd/e1000_*.c` and `.h` are the unmodified FreeBSD 11.4 files
from `sys/dev/e1000` (licence: `e1000.LICENSE`). They are the hardware layer
shared by `em`, `igb` and `lem`, and are compiled as C++ with the include
shims in `src/compat/freebsd/include` (`<sys/param.h>`, `<machine/bus.h>`, ...
forward to this layer). `e1000_82542.c` additionally gets
`include/e1000_cxx.h` force-included, because C++ rejects an enum compound
assignment that C accepts. `make test-net` runs the code against a fake
register file (`tests/net/test_e1000_core.cpp`). Nothing calls it yet: the
`if_em` driver on top of it comes next.

## virtio-net (`vtnet`)

The virtio-net driver is built from unmodified FreeBSD 11.4 sources in
`src/drivers/freebsd/dev/virtio/`:

| Source                    | Role                                                              |
| ------------------------- | ----------------------------------------------------------------- |
| `virtio.c`                | feature negotiation helpers, device-config accessors              |
| `virtqueue.c`             | split virtqueues (descriptor ring, indirect descriptors)          |
| `pci/virtio_pci.c`        | the PCI transport; adds a child `virtio` device                   |
| `network/if_vtnet.c`      | the NIC driver, bound to that child                               |

How it fits together:

- **Bus hierarchy.** `virtio_pci` is registered on `pci`; it creates a child
  device with `device_add_child()` and attaches it with
  `bus_generic_attach()`. `vtnet` is registered with
  `DRIVER_MODULE(vtnet, virtio_pci, ...)`, so it probes against that child
  rather than a PCI function. The parent answers the child's
  `VIRTIO_BUS_*` calls through its method table, found by name with
  `device_find_method()` (`include/virtio_bus_if.h`, `include/virtio_if.h`).
- **Legacy transport only.** FreeBSD 11.4 speaks the legacy virtio-PCI
  interface (registers in an I/O-port BAR0). `bus_space_*` performs `IN`/`OUT`
  when the resource is an I/O port (tag 1) and MMIO loads/stores otherwise.
  QEMU's `-device virtio-net-pci` exposes this interface.
- **Polled, no MSI.** MSI and MSI-X report none, so the driver uses the
  legacy INTx line, which the kernel polls like every other FreeBSD NIC here.
- **Module events.** `DRIVER_MODULE`'s event handler runs once with
  `MOD_LOAD` when the driver registers (vtnet creates its transmit-header
  zone there).
- **C-versus-C++.** `virtqueue.c` is built from a generated copy in which one
  nested struct becomes a use of a global one (the Makefile checks the
  upstream layout and stops if it changes). `if_vtnet.c` is built with
  `include/vtnet_cxx.h` force-included. Details are in
  `src/drivers/freebsd/README.txt`.

Limits worth knowing: no virtio-mmio, no modern (virtio 1.0) transport, no
multiqueue negotiation by QEMU's default settings, and a frame carrying a
VLAN tag is dropped on transmit (`ether_vlanencap` is a stub; nothing here
sets a tag).

Testing: `make test-net` runs `tests/net/test_virtqueue.cpp` (the unmodified
virtqueue code against a simulated device ring) and the bus-hierarchy and
module-event checks in `tests/net/test_device.cpp`. For the whole stack, boot
`zanop-server.iso` in QEMU with
`-netdev user,id=n0 -device virtio-net-pci,netdev=n0`; the serial console
should show `vtnet0: <VirtIO Networking Adapter> attached` and
`dhcp: bound`.
