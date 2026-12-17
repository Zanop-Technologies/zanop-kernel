// SPDX-License-Identifier: AGPL-3.0-or-later
// Zanop OS -- MBR and GPT partition table parser. See partition.hpp.
//
// Written from the UEFI specification's description of the GPT layout and the
// classic PC MBR / EBR layout; no code from other implementations.

#include "partition.hpp"

namespace FS {
namespace Partitions {

namespace {

// ---- little-endian helpers ---------------------------------------------------

u32 le32(const u8* p) {
	return static_cast<u32>(p[0]) | (static_cast<u32>(p[1]) << 8) |
	       (static_cast<u32>(p[2]) << 16) | (static_cast<u32>(p[3]) << 24);
}

u64 le64(const u8* p) {
	return static_cast<u64>(le32(p)) | (static_cast<u64>(le32(p + 4)) << 32);
}

bool has_boot_signature(const u8* sector) {
	return sector[510] == 0x55 && sector[511] == 0xAA;
}

void clear(Table& table) {
	table.scheme = Scheme::None;
	table.gpt_backup_used = false;
	table.count = 0;
}

bool add(Table& table, u32 number, u64 start, u64 count, bool linux_fs, u8 mbr_type) {
	if (table.count >= MAX_PARTITIONS) return false;
	Partition& entry = table.entries[table.count++];
	entry.number = number;
	entry.start_lba = start;
	entry.sector_count = count;
	entry.linux_fs = linux_fs;
	entry.mbr_type = mbr_type;
	return true;
}

// ---- GPT -----------------------------------------------------------------------

constexpr u32 GPT_HEADER_MIN = 92;
constexpr u32 GPT_MAX_ENTRIES = 4096;    // the usual array holds 128

const u8 GPT_SIGNATURE[8] = { 'E', 'F', 'I', ' ', 'P', 'A', 'R', 'T' };

bool all_zero(const u8* p, usize length) {
	for (usize i = 0; i < length; ++i) {
		if (p[i] != 0) return false;
	}
	return true;
}

bool same_bytes(const u8* a, const u8* b, usize length) {
	for (usize i = 0; i < length; ++i) {
		if (a[i] != b[i]) return false;
	}
	return true;
}

// Reads and checks the GPT header at `lba` and its entry array, then fills
// `out`. Nothing is kept unless both CRCs match.
bool read_gpt(ReadSector read, void* ctx, u64 disk_sectors, u64 lba, Table& out) {
	u8 sector[SECTOR_SIZE];
	if (lba == 0 || lba >= disk_sectors || !read(ctx, lba, sector)) return false;
	if (!same_bytes(sector, GPT_SIGNATURE, sizeof(GPT_SIGNATURE))) return false;

	const u32 header_size = le32(sector + 12);
	if (header_size < GPT_HEADER_MIN || header_size > SECTOR_SIZE) return false;
	const u32 stored_crc = le32(sector + 16);
	u8 header[SECTOR_SIZE];
	for (u32 i = 0; i < header_size; ++i) header[i] = sector[i];
	header[16] = header[17] = header[18] = header[19] = 0;   // CRC field counts as zero
	if (crc32(0, header, header_size) != stored_crc) return false;

	if (le64(sector + 24) != lba) return false;              // MyLBA: where it really is
	const u64 first_usable = le64(sector + 40);
	const u64 last_usable = le64(sector + 48);
	const u64 entries_lba = le64(sector + 72);
	const u32 entry_count = le32(sector + 80);
	const u32 entry_size = le32(sector + 84);
	const u32 entries_crc = le32(sector + 88);
	if (first_usable == 0 || first_usable > last_usable || last_usable >= disk_sectors) return false;
	if (entry_count == 0 || entry_count > GPT_MAX_ENTRIES) return false;
	// 128 * 2^n per the spec; capping at one sector keeps entries inside one read.
	if (entry_size != 128 && entry_size != 256 && entry_size != 512) return false;
	const u64 array_bytes = static_cast<u64>(entry_count) * entry_size;
	const u64 array_sectors = (array_bytes + SECTOR_SIZE - 1) / SECTOR_SIZE;
	if (entries_lba == 0 || entries_lba == lba || entries_lba >= disk_sectors ||
	    array_sectors > disk_sectors - entries_lba) return false;

	Table found;
	clear(found);
	found.scheme = Scheme::Gpt;
	u32 crc = 0;
	u32 index = 0;
	for (u64 s = 0; s < array_sectors; ++s) {
		if (!read(ctx, entries_lba + s, sector)) return false;
		const u64 left = array_bytes - s * SECTOR_SIZE;
		const u32 used = left < SECTOR_SIZE ? static_cast<u32>(left) : SECTOR_SIZE;
		crc = crc32(crc, sector, used);
		for (u32 offset = 0; offset + entry_size <= used; offset += entry_size, ++index) {
			const u8* entry = sector + offset;
			if (all_zero(entry, 16)) continue;               // unused slot
			const u64 first = le64(entry + 32);
			const u64 last = le64(entry + 40);              // inclusive
			if (first < first_usable || first > last || last > last_usable) continue;
			add(found, index + 1, first, last - first + 1,
			    same_bytes(entry, GPT_TYPE_LINUX, 16), 0);
		}
	}
	if (crc != entries_crc) return false;
	out = found;
	return true;
}

// ---- MBR -----------------------------------------------------------------------

constexpr u32 MBR_TABLE = 446;
constexpr u32 MBR_ENTRY = 16;
constexpr u32 MAX_LOGICAL = 64;          // bound on the EBR chain walk

bool is_extended(u8 type) { return type == 0x05 || type == 0x0F || type == 0x85; }

struct MbrEntry {
	u8 status;
	u8 type;
	u32 start;
	u32 count;
};

MbrEntry mbr_entry(const u8* sector, u32 slot) {
	const u8* e = sector + MBR_TABLE + slot * MBR_ENTRY;
	return MbrEntry{ e[0], e[4], le32(e + 8), le32(e + 12) };
}

// Follows the EBR chain of the extended partition at [ext_start, ext_start +
// ext_count) and adds its logical partitions. A broken link ends the walk;
// what was found up to there is kept.
void read_logical(ReadSector read, void* ctx, u64 ext_start, u64 ext_count, Table& out) {
	const u64 ext_end = ext_start + ext_count;
	u64 ebr = ext_start;
	u8 sector[SECTOR_SIZE];
	for (u32 step = 0; step < MAX_LOGICAL; ++step) {
		if (!read(ctx, ebr, sector) || !has_boot_signature(sector)) return;
		const MbrEntry logical = mbr_entry(sector, 0);
		const MbrEntry next = mbr_entry(sector, 1);
		if (logical.type != 0 && logical.count != 0 && logical.start != 0) {
			const u64 start = ebr + logical.start;
			if (start < ext_end && logical.count <= ext_end - start) {
				if (!add(out, 5 + step, start, logical.count,
				         logical.type == MBR_TYPE_LINUX, logical.type)) return;
			}
		}
		if (!is_extended(next.type) || next.count == 0) return;
		const u64 following = ext_start + next.start;
		// Links only move forward, so a crafted chain cannot loop.
		if (following <= ebr || following >= ext_end) return;
		ebr = following;
	}
}

} // namespace

u32 crc32(u32 crc, const u8* data, usize length) {
	crc = ~crc;
	for (usize i = 0; i < length; ++i) {
		crc ^= data[i];
		for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
	}
	return ~crc;
}

bool read_table(ReadSector read, void* ctx, u64 disk_sectors, Table& out) {
	clear(out);
	if (read == nullptr || disk_sectors < 2) return false;
	u8 mbr[SECTOR_SIZE];
	if (!read(ctx, 0, mbr) || !has_boot_signature(mbr)) return false;

	// A partition table has 0x00 or 0x80 in every boot flag; boot code or a
	// FAT/NTFS boot sector at LBA 0 almost never does.
	bool protective = false;
	for (u32 slot = 0; slot < 4; ++slot) {
		const MbrEntry e = mbr_entry(mbr, slot);
		if (e.status != 0x00 && e.status != 0x80) return false;
		if (e.type == MBR_TYPE_PROTECTIVE) protective = true;
	}

	if (protective) {
		if (read_gpt(read, ctx, disk_sectors, 1, out)) return true;
		if (read_gpt(read, ctx, disk_sectors, disk_sectors - 1, out)) {
			out.gpt_backup_used = true;
			return true;
		}
		clear(out);                                   // fall through to a hybrid MBR
	}

	// Primary entries: every used one has to fit on the disk and not overlap
	// another, or the sector is not trusted as a table at all.
	MbrEntry used[4];
	u32 used_slot[4];
	u32 used_count = 0;
	for (u32 slot = 0; slot < 4; ++slot) {
		const MbrEntry e = mbr_entry(mbr, slot);
		if (e.type == 0 || e.type == MBR_TYPE_PROTECTIVE) continue;
		if (e.start == 0 || e.count == 0 || e.start >= disk_sectors ||
		    e.count > disk_sectors - e.start) return false;
		for (u32 other = 0; other < used_count; ++other) {
			const MbrEntry& o = used[other];
			if (static_cast<u64>(e.start) < static_cast<u64>(o.start) + o.count &&
			    static_cast<u64>(o.start) < static_cast<u64>(e.start) + e.count) return false;
		}
		used[used_count] = e;
		used_slot[used_count] = slot;
		++used_count;
	}
	if (used_count == 0) return false;

	out.scheme = Scheme::Mbr;
	for (u32 i = 0; i < used_count; ++i) {
		const MbrEntry& e = used[i];
		if (is_extended(e.type)) continue;
		add(out, used_slot[i] + 1, e.start, e.count, e.type == MBR_TYPE_LINUX, e.type);
	}
	for (u32 i = 0; i < used_count; ++i) {
		if (is_extended(used[i].type)) read_logical(read, ctx, used[i].start, used[i].count, out);
	}
	return true;
}

} // namespace Partitions
} // namespace FS
