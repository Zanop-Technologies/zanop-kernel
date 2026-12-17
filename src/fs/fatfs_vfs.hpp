// SPDX-License-Identifier: AGPL-3.0-or-later
// Zanop OS -- FatFs wrapped as a VFS filesystem driver ("fat").
//
// The driver is a thin adapter: every FsOps entry maps onto one or two FatFs
// calls. The on-disk layout is unchanged from before the VFS existed (a FAT16
// volume whose boot sector sits at LBA 1 of the disk, i.e. at LBA 0 of the
// "ataNv1" / "ram0v1" block devices, see blockdev.hpp).
//
// FatFs is configured single-volume (FF_VOLUMES 1), so only one "fat" mount can
// exist at a time; a second mount fails with VFS::Error::Busy.
//
// FatFs has no permission model: chmod/chown live in an in-memory table that
// is lost at unmount/reboot (same limitation the FS:: front-end always had).
#pragma once

#include "vfs.hpp"

namespace FS {
namespace FatVfs {

// Registers the driver with the VFS. Safe to call more than once.
void register_driver();

// Writes a fresh, empty FAT16 volume over the whole block device (boot sector
// at its LBA 0). The device must not be mounted. f_mkfs is disabled in the
// FatFs build, so the BPB is laid out by hand; the FAT and cluster size are
// derived from the device size so FatFs accepts the result.
bool format(int device_id);

extern const VFS::FsOps ops;

} // namespace FatVfs
} // namespace FS
