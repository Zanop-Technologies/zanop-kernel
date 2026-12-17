// SPDX-License-Identifier: AGPL-3.0-or-later
// Zanop OS -- registers the boot-time storage (ATA disks, RAM disk) with the
// VFS block-device registry.
//
// Every disk gets two entries:
//   ataN    the whole disk, LBA 0 onwards          (raw access, partition probing)
//   ataNv1  the legacy volume window: starts at LBA 1 (sector 0 stays free for
//           the boot sector chain and the Bastion attestation record)
// The RAM disk used when no usable disk exists is registered the same way as
// ram0 / ram0v1. FatFs volumes are mounted from the "v1" windows, which is the
// on-disk layout the kernel has always used (FAT16 at LBA 1).
//
// An ATA disk with an MBR or GPT partition table (see partition.hpp) also gets
// one entry per partition, "ataNpM" with M the partition's number in the table
// (at most Partitions::MAX_PARTITIONS per disk). The table is read once, when
// the disk is first registered. In ext4 builds (the default; `make EXT4=0`
// opts out) a disk WITHOUT a partition table instead gets "ataNe": the ext4
// window at LBA 2048 (1 MiB in, the usual alignment), for images that carry a
// bare filesystem there.
#pragma once

#include "../types.hpp"

namespace FS {
namespace BlockDevices {

// Identifier FS::format()/FS::mount() use for the RAM disk (ATA disks use
// their index). Same value as DISKIO_RAM_DEVICE.
constexpr size_t RAM_DEVICE = 0xFFFF;

// First sector of the legacy FAT volume window.
constexpr uint32_t VOLUME_START_LBA = 1;

// First sector of the ext4 volume window (EXT4=1 builds only).
constexpr uint32_t EXT4_START_LBA = 2048;

// Registers every ATA disk and the RAM disk. Safe to call again: entries that
// are already registered are skipped, so disks found later are picked up.
void register_all();

// VFS id of the legacy volume window of ATA disk `index`, or of the RAM disk
// when `index == RAM_DEVICE`. -1 when that device is not registered.
int volume_device(size_t index);

// VFS id of the ext4 window of ATA disk `index`; -1 when it is not registered
// (always -1 in `make EXT4=0` builds, when the disk is too small, or when it
// has a partition table).
int ext4_device(size_t index);

// True when ATA disk `index` carries a usable MBR or GPT partition table.
bool has_partition_table(size_t index);

// Number of partitions found on ATA disk `index` (0 without a table).
size_t partition_count(size_t index);

// VFS id of the `slot`-th partition (table order) of ATA disk `index`; -1 when
// out of range or not registered.
int partition_device(size_t index, size_t slot);

// True when that partition is typed as a Linux filesystem (MBR 0x83 or the
// GPT Linux filesystem GUID).
bool partition_is_linux(size_t index, size_t slot);

// Legacy id (ATA index or RAM_DEVICE) behind a VFS volume-window id -- the FAT
// window, a partition or, in ext4 builds, the ext4 window of that disk -- or
// (size_t)-1 when the id is not one of ours.
size_t legacy_id(int vfs_id);

} // namespace BlockDevices
} // namespace FS
