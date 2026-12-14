// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Zanop OS -- FreeBSD network-driver compatibility layer (see
// LICENSES/exempt/BSD-drivers-exception.txt). Original to Zanop; may be
// redistributed under BSD-3-Clause instead of the kernel's AGPL-3.0.

#ifndef COMPAT_FREEBSD_PCIREG_HPP
#define COMPAT_FREEBSD_PCIREG_HPP

// <dev/pci/pcireg.h>: configuration-space offsets and bits (PCI 3.0 and
// PCI Express), with FreeBSD's names.

// Type 0 header.
#define PCIR_VENDOR       0x00
#define PCIR_DEVICE       0x02
#define PCIR_COMMAND      0x04
#define PCIR_STATUS       0x06
#define PCIR_REVID        0x08
#define PCIR_PROGIF       0x09
#define PCIR_SUBCLASS     0x0a
#define PCIR_CLASS        0x0b
#define PCIR_CACHELNSZ    0x0c
#define PCIR_LATTIMER     0x0d
#define PCIR_HDRTYPE      0x0e
#define PCIR_BIST         0x0f
#define PCIR_BAR(x)       (0x10 + (x) * 4)
#define PCIR_MAX_BAR_0    5
#define PCIR_CIS          0x28
#define PCIR_SUBVEND_0    0x2c
#define PCIR_SUBDEV_0     0x2e
#define PCIR_BIOS         0x30
#define PCIR_CAP_PTR      0x34
#define PCIR_INTLINE      0x3c
#define PCIR_INTPIN       0x3d

#define PCIM_HDRTYPE      0x7f
#define PCIM_MFDEV        0x80

#define PCIM_CMD_PORTEN       0x0001
#define PCIM_CMD_MEMEN        0x0002
#define PCIM_CMD_BUSMASTEREN  0x0004
#define PCIM_CMD_MWRICEN      0x0010
#define PCIM_CMD_PERRESPEN    0x0040
#define PCIM_CMD_SERRESPEN    0x0100
#define PCIM_CMD_INTxDIS      0x0400

#define PCIM_BAR_IO_BASE   0xfffffffc
#define PCIM_BAR_MEM_BASE  0xfffffff0
#define PCIM_BAR_MEM_TYPE  0x00000006
#define PCIM_BAR_MEM_64    0x00000004
#define PCIM_BAR_IO_SPACE  0x00000001

// Capability ids and the capability header.
#define PCIY_PMG       0x01
#define PCIY_MSI       0x05
#define PCIY_PCIX      0x07
#define PCIY_EXPRESS   0x10
#define PCIY_MSIX      0x11

// Power management capability.
#define PCIR_POWER_CAP     0x2
#define PCIR_POWER_STATUS  0x4
#define PCIM_PSTAT_D0      0x0000
#define PCIM_PSTAT_PWRMASK 0x0003
#define PCIM_PSTAT_PMEENABLE 0x0100
#define PCIM_PSTAT_PME     0x8000

// PCI Express capability (offsets from the capability).
#define PCIER_FLAGS        0x2
#define PCIER_DEVICE_CAP   0x4
#define PCIER_DEVICE_CTL   0x8
#define PCIER_LINK_CAP     0xc
#define PCIER_LINK_CTL     0x10
#define PCIER_LINK_STA     0x12
#define PCIEM_CTL_RELAXED_ORD_ENABLE 0x0010
#define PCIEM_CTL_MAX_READ_REQUEST   0x7000
#define PCIEM_LINK_CAP_ASPM          0x00000c00
#define PCIEM_LINK_CTL_ASPMC         0x0003
#define PCIEM_LINK_CTL_ASPMC_L0S     0x0001
#define PCIEM_LINK_CTL_ASPMC_L1      0x0002

#endif
