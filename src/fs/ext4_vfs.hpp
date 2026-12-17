// SPDX-License-Identifier: AGPL-3.0-or-later
// Zanop OS -- lwext4 wrapped as a VFS filesystem driver ("ext4").
//
// Opt-in: the driver only exists in `make EXT4=1` builds (ZANOP_EXT4_ENABLED).
// Fixing the lwext4 sources themselves (RB_HEAD in ext4_journal.h, the
// goto/overload errors in ext4_fs.c / ext4_dir_idx.c) is a separate task; this
// file only talks to lwext4 through its public API (src/fs/ext4/ext4.h).
//
// Accepts ext2, ext3 and ext4 volumes (whatever lwext4 itself will mount).
// Each VFS mount gets one lwext4 block device ("zdN") and one lwext4 mount
// point ("/zN/"); the driver prefixes every path with the latter. At most
// MAX_VOLUMES ext4 volumes can be mounted at once (one more fails with
// Error::TooMany); lwext4's CONFIG_EXT4_MOUNTPOINTS_COUNT and
// CONFIG_EXT4_BLOCKDEVS_COUNT (src/fs/ext4/ext4_config.h) are set to match.
//
// Unlike lwext4's own ext4_dir_rm(), rmdir() refuses non-empty directories
// (the VFS contract), and growing a file via truncate()/write() past EOF is
// done here by writing zeros because lwext4's ftruncate only shrinks.
#pragma once

#include "vfs.hpp"

namespace FS {
namespace Ext4Vfs {

// Most ext4 volumes mounted at the same time.
constexpr int MAX_VOLUMES = 8;

// Registers the driver with the VFS. Safe to call more than once. Register it
// before the FAT driver: probing runs in registration order.
void register_driver();

extern const VFS::FsOps ops;

} // namespace Ext4Vfs
} // namespace FS
