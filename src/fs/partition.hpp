// SPDX-License-Identifier: AGPL-3.0-or-later
// Zanop OS -- MBR and GPT partition table parser.
//
// Reads the partition table of a whole disk through a sector-read callback and
// returns where each partition lies. Nothing here writes to the disk, and the
// parser keeps no state, so the same code runs in the kernel (blockdev.cpp) and
// in the host tests (tests/fs/test_partition.cpp).
//
// What is understood:
//   - GPT, when sector 0 is a protective (or hybrid) MBR, i.e. has an entry of
//     type 0xEE. The primary header (LBA 1) is used when its header CRC32 and
//     its entry-array CRC32 check out; otherwise the backup header in the last
//     sector of the disk is tried. Entries with an all-zero type GUID are
//     empty and skipped.
//   - MBR: the four primary entries, plus the logical partitions inside an
//     extended partition (types 0x05, 0x0F, 0x85), numbered from 5 like Linux
//     does. A sector 0 whose boot flags or extents make no sense is treated as
//     "no table" so boot code or a FAT boot sector is never read as one.
// When a protective MBR is present but neither GPT header is valid, the other
// entries of the MBR (a hybrid MBR) are used, if there are any.
//
// Sector size is fixed at 512 bytes, which is all the ATA driver supports.
#pragma once

namespace FS {
namespace Partitions {

using u8 = __UINT8_TYPE__;
using u32 = __UINT32_TYPE__;
using u64 = __UINT64_TYPE__;
using usize = __SIZE_TYPE__;

constexpr u32 SECTOR_SIZE = 512;

// Most partitions kept per disk; further entries are ignored.
constexpr usize MAX_PARTITIONS = 8;

// MBR type byte and GPT type GUID of a Linux filesystem partition.
constexpr u8 MBR_TYPE_LINUX = 0x83;
constexpr u8 MBR_TYPE_PROTECTIVE = 0xEE;
// 0FC63DAF-8483-4772-8E79-3D69D8477DE4 in the on-disk (mixed-endian) order.
constexpr u8 GPT_TYPE_LINUX[16] = {
	0xAF, 0x3D, 0xC6, 0x0F, 0x83, 0x84, 0x72, 0x47,
	0x8E, 0x79, 0x3D, 0x69, 0xD8, 0x47, 0x7D, 0xE4,
};

enum class Scheme : u8 { None, Mbr, Gpt };

struct Partition {
	u32 number;          // 1-based: GPT entry index + 1, MBR 1-4 primary, 5+ logical
	u64 start_lba;       // absolute, from the start of the disk
	u64 sector_count;
	bool linux_fs;       // MBR 0x83 or the GPT Linux filesystem GUID
	u8 mbr_type;         // MBR type byte; 0 for GPT entries
};

struct Table {
	Scheme scheme;
	bool gpt_backup_used;            // the primary GPT header was bad
	usize count;
	Partition entries[MAX_PARTITIONS];
};

// Reads one 512-byte sector at absolute `lba` of the disk.
using ReadSector = bool (*)(void* ctx, u64 lba, u8* buffer);

// Fills `out` with the partitions of a disk of `disk_sectors` sectors. Returns
// false (and out.scheme == Scheme::None, out.count == 0) when there is no
// usable table or sector 0 cannot be read.
bool read_table(ReadSector read, void* ctx, u64 disk_sectors, Table& out);

// CRC-32 (IEEE 802.3, the one GPT uses). `crc` is the running value: start
// with 0 and feed the result back in to checksum data in pieces.
u32 crc32(u32 crc, const u8* data, usize length);

} // namespace Partitions
} // namespace FS
