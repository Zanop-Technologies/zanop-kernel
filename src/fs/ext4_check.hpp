// SPDX-License-Identifier: AGPL-3.0-or-later
// Zanop OS -- read-only ext2/3/4 consistency check (the shell's `fcheck`).
//
// Reads the volume through the VFS block-device API and never writes, so it is
// safe on a mounted volume (the ext4 driver's block cache is write-through).
// What it checks:
//   - the superblock: magic, geometry, free counts, and its crc32c checksum on
//     metadata_csum volumes
//   - every group descriptor: its checksum (crc32c for metadata_csum, crc16 for
//     gdt_csum), bitmap/table locations, and free counts against the group size
//   - the free counts in each descriptor against the block and inode bitmaps
//     (groups flagged BLOCK_UNINIT / INODE_UNINIT have no bitmap to count)
//   - the sum of the per-group free counts against the superblock
// It does not walk inodes or directories, and it repairs nothing.
//
// No kernel dependencies besides vfs.hpp, so the host tests link it directly.
#pragma once

#include "vfs.hpp"

namespace FS {
namespace Ext4Check {

// Receives one finding per call, without a trailing newline.
using Emit = void (*)(const char* line);

struct Report {
	bool superblock_found;       // the ext magic was there
	unsigned errors;             // inconsistencies
	unsigned warnings;           // things e2fsck fixes silently, or that were skipped
	VFS::u32 block_size;
	VFS::u32 groups;             // block groups on the volume
	VFS::u32 groups_checked;     // descriptors that were read
	VFS::u64 blocks_total;
	VFS::u64 blocks_free;        // sum of the per-group free counts
	VFS::u32 inodes_total;
	VFS::u32 inodes_free;
	const char* checksum;        // "crc32c (metadata_csum)", "crc16 (gdt_csum)" or "none"
};

// Checks the volume on VFS block device `device_id`. `emit` may be nullptr.
// `mounted`: the volume is in use, so the superblock on disk is allowed to lag
// behind (the driver keeps its free counts in memory until the unmount, and
// lwext4 marks a mounted volume "not clean" and, with a journal, "needs
// recovery"); those checks are skipped.
Report check(int device_id, Emit emit, bool mounted = false);

// Exposed for the host tests.
VFS::u32 crc32c(VFS::u32 crc, const void* data, VFS::usize length);
VFS::u16 crc16(VFS::u16 crc, const void* data, VFS::usize length);

} // namespace Ext4Check
} // namespace FS
