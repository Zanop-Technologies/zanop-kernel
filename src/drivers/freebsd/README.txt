FreeBSD network-driver sources (upstream, unmodified)
=====================================================

This directory holds verbatim FreeBSD driver sources: if_em.c/if_em.h,
if_igb.c, if_lem.c and their headers, and dev/virtio/ (virtio.c,
virtqueue.c, pci/virtio_pci.c and network/if_vtnet.c with their headers, kept
in the upstream directory layout). They are NOT part of the Zanop kernel proper --
they are BSD-licensed files brought in under the BSD-drivers-exception
(LICENSES/exempt/BSD-drivers-exception.txt) and keep their original FreeBSD
license, notices and SVN/CVS revision tags.

Rule: drop upstream files in here unchanged (allowed: adjusting ONLY the
#include block per the compat shim headers below, if the driver cannot
otherwise resolve <sys/mbuf.h> etc.). All behaviour lives in
src/compat/freebsd/ -- never edit the upstream driver logic.

Per-file license: each file keeps its SPDX header (usually BSD-2-Clause or
BSD-3-Clause, (c) The FreeBSD Project / Intel). The glue translation units
that link them to Zanop (src/net/nic_bus.cpp registration) are original to
Zanop and dual-licensed BSD-3-Clause AND BSD-drivers-exception.

One build-time exception: virtqueue.c declares `struct vq_desc_extra` inside
`struct virtqueue`, which C++ scopes differently from C. The Makefile builds it
from a generated copy in which only that nested definition is replaced by a
use of the equivalent global struct (src/compat/freebsd/include/virtqueue_cxx.h).
The file here is never edited; the Makefile fails loudly if upstream's layout
changes so the substitution no longer matches.

dev/virtio/network/if_vtnet.c, if_vtnetvar.h, virtio_net.h (FreeBSD 11.4)
  Unmodified. if_vtnet.c is built with src/compat/freebsd/include/vtnet_cxx.h
  force-included, which (after the compat headers are read) renames the
  `class` member of struct virtio_net_ctrl_hdr, a C++ keyword, and drops the
  DRIVER_MODULE(vtnet, virtio_mmio, ...) line, since only the PCI transport
  exists here. DRIVER_MODULE's event handler (vtnet_modevent creates the
  transmit-header zone) is called with MOD_LOAD when the driver registers.
