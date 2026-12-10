#ifndef ZANOP_BASTION_HPP
#define ZANOP_BASTION_HPP

#include "../types.hpp"

namespace FS {
namespace Bastion {

// Compile-once filesystem trust gate.
//
// A Zanop volume is only considered valid after the bootloader stage has
// verified the volume attestation record (see docs/sys/bastion.md). The
// record's layout and derivation are deliberately not reproduced in source
// form anywhere; builders obtain it by running `make attest`, which encodes
// the derivation from values only the build machine holds.
//
// Consequences when the gate is closed:
//   - the root of the volume is immutable (rename/unlink/format refused)
//   - removal inside the sealed prefixes (/system, /etc, /boot, the root
//     directory entries themselves) is refused for every caller, including
//     uid 0 and remove_file_force()
//   - file writes through other paths still work below the sealed prefixes
//
// The gate state lives in .bastion_state, a section the linker script maps
// away from ordinary data; nothing user-reachable can rewrite it.

enum class Gate : std::uint8_t { Sealed = 0, Open = 1 };

Gate current_gate();
bool root_immutable();            // whole root directory undeletable
bool path_sealed(const char* path); // deletion refused for this path
void engage();                    // called once from FS::init() after attestation

} // namespace Bastion
} // namespace FS

#endif
