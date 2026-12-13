// SPDX-License-Identifier: BSD-3-Clause AND BSD-drivers-exception
// Force-included when the Intel shared code is built as C++ (-include).
// C allows `enum_var &= ~enum_value`; C++ does not. Instead of editing
// upstream e1000_82542.c, give the enum the operators C++ is missing.
#ifndef ZANOP_E1000_CXX_H
#define ZANOP_E1000_CXX_H
#include "e1000_api.h"
static inline enum e1000_fc_mode& operator&=(enum e1000_fc_mode& a, int b) {
    return a = static_cast<enum e1000_fc_mode>(static_cast<int>(a) & b);
}
#endif
