// SPDX-License-Identifier: AGPL-3.0-or-later
// Zanop OS -- ext4 (lwext4) mount surface. See ext4_adapter.cpp.

#ifndef FS_EXT4_ADAPTER_HPP
#define FS_EXT4_ADAPTER_HPP

#include "../types.hpp"

struct ext4_blockdev;

namespace FS {
namespace Ext4 {

// Bind (or reuse) an lwext4 block device for `device_id`, with the volume
// starting at `start_lba`. Returns nullptr when the device does not exist
// or all binding slots are taken.
struct ext4_blockdev* acquire(size_t device_id, uint32_t start_lba);

// Drop the binding for `device_id` (no-op when unbound).
void release(size_t device_id);

} // namespace Ext4
} // namespace FS

#endif
