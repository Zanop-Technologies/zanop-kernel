// SPDX-License-Identifier: AGPL-3.0-or-later
// Zanop OS -- read-only ext2/3/4 consistency check. See ext4_check.hpp.
//
// Field offsets and checksum rules follow the on-disk format as documented in
// the Linux kernel's Documentation/filesystems/ext4 (no code is taken from it).

#include "ext4_check.hpp"

namespace FS {
namespace Ext4Check {

using VFS::u8;
using VFS::u16;
using VFS::u32;
using VFS::u64;
using VFS::usize;

namespace {

constexpr u32 MAX_SECTOR = 4096;
constexpr u32 SB_OFFSET = 1024;
constexpr u32 SB_SIZE = 1024;
constexpr u16 EXT_MAGIC = 0xEF53;
constexpr u32 MAX_DESC_SIZE = 1024;
constexpr u32 MAX_REPORTED = 8;          // findings per kind before going quiet

// Feature bits.
constexpr u32 RO_GDT_CSUM = 0x0010;
constexpr u32 RO_BIGALLOC = 0x0200;
constexpr u32 RO_METADATA_CSUM = 0x0400;
constexpr u32 INCOMPAT_RECOVER = 0x0004;
constexpr u32 INCOMPAT_META_BG = 0x0010;
constexpr u32 INCOMPAT_64BIT = 0x0080;
constexpr u32 INCOMPAT_CSUM_SEED = 0x2000;

// Group descriptor flags.
constexpr u16 BG_INODE_UNINIT = 0x0001;
constexpr u16 BG_BLOCK_UNINIT = 0x0002;

// Superblock fields (byte offsets).
constexpr u32 S_INODES_COUNT = 0x00;
constexpr u32 S_BLOCKS_COUNT_LO = 0x04;
constexpr u32 S_FREE_BLOCKS_LO = 0x0C;
constexpr u32 S_FREE_INODES = 0x10;
constexpr u32 S_FIRST_DATA_BLOCK = 0x14;
constexpr u32 S_LOG_BLOCK_SIZE = 0x18;
constexpr u32 S_LOG_CLUSTER_SIZE = 0x1C;
constexpr u32 S_BLOCKS_PER_GROUP = 0x20;
constexpr u32 S_INODES_PER_GROUP = 0x28;
constexpr u32 S_MAGIC = 0x38;
constexpr u32 S_STATE = 0x3A;
constexpr u32 S_REV_LEVEL = 0x4C;
constexpr u32 S_FEATURE_INCOMPAT = 0x60;
constexpr u32 S_FEATURE_RO_COMPAT = 0x64;
constexpr u32 S_UUID = 0x68;
constexpr u32 S_DESC_SIZE = 0xFE;
constexpr u32 S_BLOCKS_COUNT_HI = 0x150;
constexpr u32 S_FREE_BLOCKS_HI = 0x158;
constexpr u32 S_CHECKSUM_TYPE = 0x175;
constexpr u32 S_CHECKSUM_SEED = 0x270;
constexpr u32 S_CHECKSUM = 0x3FC;

// Group descriptor fields.
constexpr u32 BG_BLOCK_BITMAP_LO = 0x00;
constexpr u32 BG_INODE_BITMAP_LO = 0x04;
constexpr u32 BG_INODE_TABLE_LO = 0x08;
constexpr u32 BG_FREE_BLOCKS_LO = 0x0C;
constexpr u32 BG_FREE_INODES_LO = 0x0E;
constexpr u32 BG_FLAGS = 0x12;
constexpr u32 BG_CHECKSUM = 0x1E;
constexpr u32 BG_BLOCK_BITMAP_HI = 0x20;
constexpr u32 BG_INODE_BITMAP_HI = 0x24;
constexpr u32 BG_INODE_TABLE_HI = 0x28;
constexpr u32 BG_FREE_BLOCKS_HI = 0x2C;
constexpr u32 BG_FREE_INODES_HI = 0x2E;

u16 le16(const u8* p) { return static_cast<u16>(p[0] | (p[1] << 8)); }
u32 le32(const u8* p) {
	return static_cast<u32>(p[0]) | (static_cast<u32>(p[1]) << 8) |
	       (static_cast<u32>(p[2]) << 16) | (static_cast<u32>(p[3]) << 24);
}

// ---- message building (no libc in the kernel) -----------------------------

struct Line {
	char text[160];
	usize length = 0;

	Line() { text[0] = '\0'; }
	Line& add(const char* s) {
		while (*s != '\0' && length + 1 < sizeof(text)) text[length++] = *s++;
		text[length] = '\0';
		return *this;
	}
	Line& num(u64 value) {
		char digits[24];
		usize n = 0;
		do { digits[n++] = static_cast<char>('0' + value % 10); value /= 10; } while (value != 0);
		while (n != 0 && length + 1 < sizeof(text)) text[length++] = digits[--n];
		text[length] = '\0';
		return *this;
	}
	Line& hex(u64 value, unsigned width) {
		static const char nibbles[] = "0123456789abcdef";
		add("0x");
		for (unsigned i = width; i-- > 0;) {
			if (length + 1 >= sizeof(text)) break;
			text[length++] = nibbles[(value >> (i * 4)) & 0xF];
		}
		text[length] = '\0';
		return *this;
	}
};

struct Checker {
	int device;
	Emit emit;
	bool mounted;
	Report report;
	// No member initialisers: the one instance is a plain zero-initialised
	// global (a function-local static with a constructor would need the C++
	// runtime's guard functions, which the kernel does not have). check()
	// sets every field before use.
	const VFS::BlockDevice* info;
	u8 sector[MAX_SECTOR];
	u64 cached_lba;

	u8 sb[SB_SIZE];
	u32 block_size;
	u32 desc_size;
	u32 incompat;
	u32 ro_compat;
	u64 first_data;
	u32 blocks_per_group;
	u32 inodes_per_group;
	u32 group_errors;                // findings already printed for groups
	u32 seed;                        // metadata_csum seed

	void finding(bool error, const Line& line) {
		if (error) ++report.errors;
		else ++report.warnings;
		if (emit == nullptr) return;
		Line out;
		out.add(error ? "error: " : "warning: ").add(line.text);
		emit(out.text);
	}
	// Group findings stop printing after MAX_REPORTED; they are still counted.
	void group_finding(bool error, const Line& line) {
		if (group_errors++ < MAX_REPORTED) { finding(error, line); return; }
		if (error) ++report.errors;
		else ++report.warnings;
	}

	// Reads `length` bytes at byte `offset` of the device.
	bool read_bytes(u64 offset, u8* out, u32 length) {
		const u32 ss = info->sector_size;
		while (length != 0) {
			const u64 lba = offset / ss;
			const u32 within = static_cast<u32>(offset % ss);
			if (lba >= info->sector_count) return false;
			if (lba != cached_lba) {
				if (!VFS::device_read(device, lba, 1, sector)) { cached_lba = ~0ull; return false; }
				cached_lba = lba;
			}
			u32 take = ss - within;
			if (take > length) take = length;
			for (u32 i = 0; i < take; ++i) out[i] = sector[within + i];
			out += take;
			offset += take;
			length -= take;
		}
		return true;
	}

	// Counts the zero bits among the first `bits` bits of the bitmap at `block`.
	bool count_free(u64 block, u32 bits, u32& free) {
		free = 0;
		u8 chunk[256];
		u64 offset = block * block_size;
		u32 left = bits;
		while (left != 0) {
			const u32 chunk_bits = left > sizeof(chunk) * 8 ? static_cast<u32>(sizeof(chunk) * 8) : left;
			const u32 bytes = (chunk_bits + 7) / 8;
			if (!read_bytes(offset, chunk, bytes)) return false;
			for (u32 bit = 0; bit < chunk_bits; ++bit) {
				if ((chunk[bit / 8] & (1u << (bit % 8))) == 0) ++free;
			}
			offset += bytes;
			left -= chunk_bits;
		}
		return true;
	}

	bool check_superblock();
	void check_groups();
};

// Holds a sector buffer and a superblock copy: kept off the (small) kernel
// stack. fcheck is not re-entrant, which the shell is not either.
Checker g_checker;

bool Checker::check_superblock() {
	if (!read_bytes(SB_OFFSET, sb, SB_SIZE)) {
		finding(true, Line().add("cannot read the superblock"));
		return false;
	}
	if (le16(sb + S_MAGIC) != EXT_MAGIC) {
		finding(true, Line().add("no ext2/3/4 superblock (magic ").hex(le16(sb + S_MAGIC), 4).add(")"));
		return false;
	}
	report.superblock_found = true;

	incompat = le32(sb + S_FEATURE_INCOMPAT);
	ro_compat = le32(sb + S_FEATURE_RO_COMPAT);
	const bool wide = (incompat & INCOMPAT_64BIT) != 0;
	const u32 log_size = le32(sb + S_LOG_BLOCK_SIZE);
	first_data = le32(sb + S_FIRST_DATA_BLOCK);
	blocks_per_group = le32(sb + S_BLOCKS_PER_GROUP);
	inodes_per_group = le32(sb + S_INODES_PER_GROUP);
	report.inodes_total = le32(sb + S_INODES_COUNT);
	report.blocks_total = le32(sb + S_BLOCKS_COUNT_LO) |
	                      (wide ? static_cast<u64>(le32(sb + S_BLOCKS_COUNT_HI)) << 32 : 0);

	// Superblock checksum first: if it is wrong nothing else in it can be trusted.
	bool sb_ok = true;
	if ((ro_compat & RO_METADATA_CSUM) != 0) {
		report.checksum = "crc32c (metadata_csum)";
		if (sb[S_CHECKSUM_TYPE] != 1) {
			finding(true, Line().add("superblock: unknown checksum type ").num(sb[S_CHECKSUM_TYPE]));
			sb_ok = false;
		} else {
			const u32 want = le32(sb + S_CHECKSUM);
			const u32 got = crc32c(~0u, sb, S_CHECKSUM);
			if (want != got) {
				finding(true, Line().add("superblock: checksum ").hex(want, 8).add(", computed ").hex(got, 8));
				sb_ok = false;
			}
		}
		seed = (incompat & INCOMPAT_CSUM_SEED) != 0 ? le32(sb + S_CHECKSUM_SEED)
		                                            : crc32c(~0u, sb + S_UUID, 16);
	} else if ((ro_compat & RO_GDT_CSUM) != 0) {
		report.checksum = "crc16 (gdt_csum)";
	}

	if (log_size > 6) {
		finding(true, Line().add("superblock: block size 1024 << ").num(log_size).add(" is not valid"));
		return false;
	}
	block_size = 1024u << log_size;
	report.block_size = block_size;
	if (le32(sb + S_REV_LEVEL) > 1) {
		finding(true, Line().add("superblock: unknown revision ").num(le32(sb + S_REV_LEVEL)));
		return false;
	}
	if (le32(sb + S_REV_LEVEL) >= 1 && wide) {
		desc_size = le16(sb + S_DESC_SIZE);
		if (desc_size < 64 || desc_size > MAX_DESC_SIZE || (desc_size & (desc_size - 1)) != 0) {
			finding(true, Line().add("superblock: group descriptor size ").num(desc_size).add(" is not valid"));
			return false;
		}
	}
	if (blocks_per_group == 0 || inodes_per_group == 0 || report.inodes_total == 0 ||
	    report.blocks_total == 0) {
		finding(true, Line().add("superblock: zero block, inode or group count"));
		return false;
	}
	// The superblock sits in block 1 of a 1 KiB-block volume, so data starts
	// there; bigalloc volumes count from cluster 0 whatever the block size.
	const bool bigalloc = (ro_compat & RO_BIGALLOC) != 0;
	const u64 want_first = (block_size == 1024 && !bigalloc) ? 1 : 0;
	if (first_data != want_first || first_data >= report.blocks_total) {
		finding(true, Line().add("superblock: first data block ").num(first_data)
		                  .add(" does not match the block size ").num(block_size));
		return false;
	}
	if (!bigalloc && blocks_per_group > 8 * block_size) {
		finding(true, Line().add("superblock: ").num(blocks_per_group)
		                  .add(" blocks per group do not fit one bitmap block"));
		return false;
	}
	if (inodes_per_group > 8 * block_size) {
		finding(true, Line().add("superblock: ").num(inodes_per_group)
		                  .add(" inodes per group do not fit one bitmap block"));
		return false;
	}
	const u64 device_bytes = info->sector_count * info->sector_size;
	if (report.blocks_total > device_bytes / block_size) {
		finding(true, Line().add("superblock: ").num(report.blocks_total).add(" blocks of ").num(block_size)
		                  .add(" bytes do not fit the ").num(device_bytes / 1024).add(" KiB device"));
		return false;
	}
	const u64 groups = (report.blocks_total - first_data + blocks_per_group - 1) / blocks_per_group;
	if (groups > 0xFFFFFFFFull ||
	    static_cast<u64>(inodes_per_group) * groups != report.inodes_total) {
		finding(true, Line().add("superblock: ").num(report.inodes_total).add(" inodes is not ")
		                  .num(inodes_per_group).add(" per group x ").num(groups).add(" groups"));
		return false;
	}
	report.groups = static_cast<u32>(groups);
	// Without meta_bg the whole descriptor table follows the superblock in
	// group 0 and is backed up at the start of group 1, so it fits in one
	// group (mke2fs refuses anything larger). Without this bound a tiny
	// blocks-per-group turns a large disk into billions of groups to walk.
	if ((incompat & INCOMPAT_META_BG) == 0 && groups > 1) {
		const u64 table_blocks = (groups * desc_size + block_size - 1) / block_size;
		if (table_blocks + 1 > blocks_per_group) {
			finding(true, Line().add("superblock: ").num(groups).add(" group descriptors (")
			                  .num(table_blocks).add(" blocks) do not fit a group of ")
			                  .num(blocks_per_group).add(" blocks"));
			return false;
		}
	}

	const u64 sb_free_blocks = le32(sb + S_FREE_BLOCKS_LO) |
	                           (wide ? static_cast<u64>(le32(sb + S_FREE_BLOCKS_HI)) << 32 : 0);
	const u32 sb_free_inodes = le32(sb + S_FREE_INODES);
	if (sb_free_blocks > report.blocks_total) {
		finding(true, Line().add("superblock: ").num(sb_free_blocks).add(" free blocks, more than the ")
		                  .num(report.blocks_total).add(" there are"));
	}
	if (sb_free_inodes > report.inodes_total) {
		finding(true, Line().add("superblock: ").num(sb_free_inodes).add(" free inodes, more than the ")
		                  .num(report.inodes_total).add(" there are"));
	}

	const u16 state = le16(sb + S_STATE);
	// lwext4 sets the error state while a volume is mounted read-write, so on
	// an unmounted volume it means "has errors or was not cleanly unmounted".
	if (!mounted && (state & 0x0002) != 0)
		finding(false, Line().add("not cleanly unmounted, or marked as having errors"));
	// A journalled volume carries the recovery flag for as long as it is mounted.
	if (!mounted && (incompat & INCOMPAT_RECOVER) != 0) finding(false, Line().add("the journal needs recovery (mount it read-write to replay it)"));
	return sb_ok;
}

void Checker::check_groups() {
	if ((incompat & INCOMPAT_META_BG) != 0) {
		finding(false, Line().add("meta_bg descriptor layout: group descriptors not checked"));
		return;
	}
	const bool wide = desc_size >= 64;
	const bool bigalloc = (ro_compat & RO_BIGALLOC) != 0;
	if (bigalloc) finding(false, Line().add("bigalloc: block bitmaps not counted"));
	// The descriptor table starts in the block after the one holding the
	// superblock (block 2 with 1 KiB blocks, block 1 otherwise).
	const u64 gdt = (static_cast<u64>(SB_OFFSET / block_size) + 1) * block_size;
	u8 desc[MAX_DESC_SIZE];
	u64 free_blocks = 0;
	u64 free_inodes = 0;

	for (u32 group = 0; group < report.groups; ++group) {
		if (!read_bytes(gdt + static_cast<u64>(group) * desc_size, desc, desc_size)) {
			finding(true, Line().add("group ").num(group).add(": cannot read its descriptor"));
			return;
		}
		++report.groups_checked;

		// Checksum.
		const u16 stored = le16(desc + BG_CHECKSUM);
		const u8 le_group[4] = {static_cast<u8>(group), static_cast<u8>(group >> 8),
		                        static_cast<u8>(group >> 16), static_cast<u8>(group >> 24)};
		if ((ro_compat & RO_METADATA_CSUM) != 0) {
			static const u8 zero[2] = {0, 0};
			u32 crc = crc32c(seed, le_group, 4);
			crc = crc32c(crc, desc, BG_CHECKSUM);
			crc = crc32c(crc, zero, 2);
			if (desc_size > BG_CHECKSUM + 2) crc = crc32c(crc, desc + BG_CHECKSUM + 2, desc_size - BG_CHECKSUM - 2);
			const u16 got = static_cast<u16>(crc & 0xFFFF);
			if (got != stored) {
				group_finding(true, Line().add("group ").num(group).add(": descriptor checksum ").hex(stored, 4)
				                        .add(", computed ").hex(got, 4));
			}
		} else if ((ro_compat & RO_GDT_CSUM) != 0) {
			u16 crc = crc16(0xFFFF, sb + S_UUID, 16);
			crc = crc16(crc, le_group, 4);
			crc = crc16(crc, desc, BG_CHECKSUM);
			if (wide && desc_size > BG_CHECKSUM + 2) crc = crc16(crc, desc + BG_CHECKSUM + 2, desc_size - BG_CHECKSUM - 2);
			if (crc != stored) {
				group_finding(true, Line().add("group ").num(group).add(": descriptor checksum ").hex(stored, 4)
				                        .add(", computed ").hex(crc, 4));
			}
		}

		const u64 block_bitmap = le32(desc + BG_BLOCK_BITMAP_LO) |
		                         (wide ? static_cast<u64>(le32(desc + BG_BLOCK_BITMAP_HI)) << 32 : 0);
		const u64 inode_bitmap = le32(desc + BG_INODE_BITMAP_LO) |
		                         (wide ? static_cast<u64>(le32(desc + BG_INODE_BITMAP_HI)) << 32 : 0);
		const u64 inode_table = le32(desc + BG_INODE_TABLE_LO) |
		                        (wide ? static_cast<u64>(le32(desc + BG_INODE_TABLE_HI)) << 32 : 0);
		const u32 group_free_blocks = le16(desc + BG_FREE_BLOCKS_LO) |
		                              (wide ? static_cast<u32>(le16(desc + BG_FREE_BLOCKS_HI)) << 16 : 0);
		const u32 group_free_inodes = le16(desc + BG_FREE_INODES_LO) |
		                              (wide ? static_cast<u32>(le16(desc + BG_FREE_INODES_HI)) << 16 : 0);
		const u16 flags = le16(desc + BG_FLAGS);
		free_blocks += group_free_blocks;
		free_inodes += group_free_inodes;

		const u64 group_start = first_data + static_cast<u64>(group) * blocks_per_group;
		u64 group_blocks = report.blocks_total - group_start;
		if (group_blocks > blocks_per_group) group_blocks = blocks_per_group;

		bool locations_ok = true;
		const u64 places[3] = {block_bitmap, inode_bitmap, inode_table};
		static const char* const names[3] = {"block bitmap", "inode bitmap", "inode table"};
		for (int i = 0; i < 3; ++i) {
			if (places[i] < first_data + 1 || places[i] >= report.blocks_total) {
				group_finding(true, Line().add("group ").num(group).add(": ").add(names[i]).add(" at block ")
				                        .num(places[i]).add(" is outside the volume"));
				locations_ok = false;
			}
		}
		if (group_free_blocks > group_blocks) {
			group_finding(true, Line().add("group ").num(group).add(": ").num(group_free_blocks)
			                        .add(" free blocks in a group of ").num(group_blocks));
		}
		if (group_free_inodes > inodes_per_group) {
			group_finding(true, Line().add("group ").num(group).add(": ").num(group_free_inodes)
			                        .add(" free inodes in a group of ").num(inodes_per_group));
		}
		if (!locations_ok) continue;

		// Free counts against the bitmaps.
		u32 counted = 0;
		if (!bigalloc && (flags & BG_BLOCK_UNINIT) == 0) {
			if (!count_free(block_bitmap, static_cast<u32>(group_blocks), counted)) {
				group_finding(true, Line().add("group ").num(group).add(": cannot read the block bitmap"));
			} else if (counted != group_free_blocks) {
				group_finding(true, Line().add("group ").num(group).add(": descriptor says ").num(group_free_blocks)
				                        .add(" free blocks, bitmap has ").num(counted));
			}
		}
		if ((flags & BG_INODE_UNINIT) == 0) {
			if (!count_free(inode_bitmap, inodes_per_group, counted)) {
				group_finding(true, Line().add("group ").num(group).add(": cannot read the inode bitmap"));
			} else if (counted != group_free_inodes) {
				group_finding(true, Line().add("group ").num(group).add(": descriptor says ").num(group_free_inodes)
				                        .add(" free inodes, bitmap has ").num(counted));
			}
		}
	}

	// bigalloc descriptors count free clusters, not blocks.
	if (bigalloc) {
		const u32 log_cluster = le32(sb + S_LOG_CLUSTER_SIZE);
		const u32 log_block = le32(sb + S_LOG_BLOCK_SIZE);
		if (log_cluster >= log_block && log_cluster - log_block < 32) free_blocks <<= (log_cluster - log_block);
	}
	report.blocks_free = free_blocks;
	report.inodes_free = static_cast<u32>(free_inodes);
	// The superblock totals are only a cache of these sums (Linux updates them
	// lazily; e2fsck corrects them without asking), so a mismatch is a warning.
	const bool wide_sb = (incompat & INCOMPAT_64BIT) != 0;
	const u64 sb_free_blocks = le32(sb + S_FREE_BLOCKS_LO) |
	                           (wide_sb ? static_cast<u64>(le32(sb + S_FREE_BLOCKS_HI)) << 32 : 0);
	const u32 sb_free_inodes = le32(sb + S_FREE_INODES);
	const bool compare = !mounted && report.groups_checked == report.groups;
	if (compare && sb_free_blocks != free_blocks) {
		finding(false, Line().add("superblock: ").num(sb_free_blocks).add(" free blocks, groups add up to ").num(free_blocks));
	}
	if (compare && sb_free_inodes != free_inodes) {
		finding(false, Line().add("superblock: ").num(sb_free_inodes).add(" free inodes, groups add up to ").num(free_inodes));
	}
	if (group_errors > MAX_REPORTED && emit != nullptr) {
		emit(Line().add("(").num(group_errors - MAX_REPORTED).add(" more group findings not shown)").text);
	}
}

} // namespace

// Reflected CRC-32C (Castagnoli, polynomial 0x82F63B78) with no final
// inversion, the form ext4 stores.
u32 crc32c(u32 crc, const void* data, usize length) {
	const u8* bytes = static_cast<const u8*>(data);
	for (usize i = 0; i < length; ++i) {
		crc ^= bytes[i];
		for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0x82F63B78u & (0u - (crc & 1u)));
	}
	return crc;
}

// Reflected CRC-16 (polynomial 0x8005, "CRC-16/ARC" without the fixed
// initial value) as used by gdt_csum.
u16 crc16(u16 crc, const void* data, usize length) {
	const u8* bytes = static_cast<const u8*>(data);
	for (usize i = 0; i < length; ++i) {
		crc = static_cast<u16>(crc ^ bytes[i]);
		for (int bit = 0; bit < 8; ++bit) {
			crc = static_cast<u16>((crc >> 1) ^ (0xA001u & (0u - (crc & 1u))));
		}
	}
	return crc;
}

Report check(int device_id, Emit emit, bool mounted) {
	Checker& checker = g_checker;
	checker.device = device_id;
	checker.emit = emit;
	checker.mounted = mounted;
	checker.report = Report{false, 0, 0, 0, 0, 0, 0, 0, 0, 0, "none"};
	checker.cached_lba = ~0ull;
	checker.block_size = 0;
	checker.desc_size = 32;
	checker.incompat = 0;
	checker.ro_compat = 0;
	checker.first_data = 0;
	checker.blocks_per_group = 0;
	checker.inodes_per_group = 0;
	checker.group_errors = 0;
	checker.seed = 0;
	checker.info = VFS::block_device(device_id);
	if (checker.info == nullptr || checker.info->sector_size == 0 ||
	    checker.info->sector_size > MAX_SECTOR) {
		checker.finding(true, Line().add("no such device"));
		return checker.report;
	}
	if (checker.check_superblock()) checker.check_groups();
	return checker.report;
}

} // namespace Ext4Check
} // namespace FS
