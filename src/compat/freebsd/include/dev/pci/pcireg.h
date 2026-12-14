// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// <dev/pci/pcireg.h>: the few PCI register offsets the Intel driver core uses.
#ifndef ZANOP_PCIREG_H
#define ZANOP_PCIREG_H
#define PCIR_COMMAND 0x04
#define PCIY_EXPRESS 0x10
#endif

// if_igb.h is plain C: its queue-state enum is declared inside struct tx_ring
// (file scope in C, struct scope in C++), and UPDATE_VF_REG() names a local
// `new`, a C++ keyword. The unmodified source cannot be changed, so while its
// header is being read (this is the last system header it includes) provide
// the enumerators at file scope and rename the keyword.
#if defined(_IF_IGB_H_) && !defined(ZANOP_IGB_SHIM)
#define ZANOP_IGB_SHIM
constexpr int IGB_QUEUE_IDLE = 1, IGB_QUEUE_WORKING = 2, IGB_QUEUE_HUNG = 4, IGB_QUEUE_DEPLETED = 8;
#define new zanop_new_
#endif
